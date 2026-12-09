"""烧录页：识别、完整读取、写入、擦除、校验。对任何由固件报告的芯片通用。"""
from __future__ import annotations

import os
import re
import time

from PySide6.QtCore import Qt, QUrl, Signal
from PySide6.QtGui import QDesktopServices
from PySide6.QtWidgets import (QCheckBox, QComboBox, QFrame, QGridLayout, QHBoxLayout, QLineEdit, QScrollArea,
                               QVBoxLayout)

from .. import flows, integrity
from .. import protocol as P
from ..progress import format_bytes
from .page import Page
from .widgets import (EmptyState, ProgressPanel, banner, button, card, confirm, hline, label, message, restyle,
                      set_state)


def capacity_text(n: int) -> str:
    if n and n % (1024 * 1024) == 0:
        return f"{n // (1024 * 1024)} MB"
    if n and n % 1024 == 0:
        return f"{n // 1024} KB"
    return format_bytes(n)


class ChipCard(QFrame):
    clicked = Signal(int)

    def __init__(self, chip: P.ChipInfo) -> None:
        super().__init__()
        self.chip = chip
        self.setObjectName("chip")
        self.setProperty("empty", "false" if chip.ready else "true")
        self.setMinimumWidth(170)
        lay = QVBoxLayout(self)
        lay.setContentsMargins(14, 12, 14, 12)
        lay.setSpacing(4)
        head = QHBoxLayout()
        head.addWidget(label(f"槽 {chip.slot}", "caption"))
        head.addStretch(1)
        pill = label("就绪" if chip.ready else ("未识别" if chip.state == P.SLOT_UNKNOWN else "空槽"))
        pill.setProperty("pill", "on" if chip.ready else ("warn" if chip.state == P.SLOT_UNKNOWN else "off"))
        head.addWidget(pill)
        lay.addLayout(head)
        if chip.ready:
            lay.addWidget(label(chip.name or "未知型号", "chipname"))
            lay.addWidget(label(f"{capacity_text(chip.capacity)} · {chip.bus_name}", "muted"))
            lay.addWidget(label(f"ID {chip.id_text}", "caption"))
            self.setCursor(Qt.CursorShape.PointingHandCursor)
        else:
            lay.addWidget(label("—", "chipname"))
            lay.addWidget(label("没有检测到芯片" if chip.state == P.SLOT_EMPTY else f"ID {chip.id_text}", "muted"))
            lay.addWidget(label(" ", "caption"))

    def mousePressEvent(self, event) -> None:  # noqa: N802
        if self.chip.ready:
            self.clicked.emit(self.chip.slot)

    def set_selected(self, selected: bool) -> None:
        self.setProperty("selected", "true" if selected else "false")
        restyle(self)


class BurnPage(Page):
    title = "烧录"
    subtitle = "选择槽位后读取、写入或擦除。实际的芯片时序由烧录器固件执行，上位机负责下发数据并核对结果。"
    scrollable = False

    def build(self) -> None:
        s = self.ctx.settings
        self.slot = 0
        self.last_read = ""
        self.cards: list = []

        self.notice = banner()
        self.body.addWidget(self.notice)
        self.empty = EmptyState("尚未连接烧录器", "")
        self.body.addWidget(self.empty)

        self.content = QFrame()
        col = QVBoxLayout(self.content)
        col.setContentsMargins(0, 0, 6, 0)
        col.setSpacing(12)
        self.scroll = QScrollArea()
        self.scroll.setWidgetResizable(True)
        self.scroll.setWidget(self.content)
        self.body.addWidget(self.scroll, 1)

        head = QHBoxLayout()
        head.addWidget(label("芯片", "title"))
        self.chip_detail = label("", "muted")
        head.addWidget(self.chip_detail, 1)
        self.btn_rescan = button("重新识别", self._rescan, tip="让固件重新扫描所有槽位。只读 ID，不改动芯片内容。")
        head.addWidget(self.btn_rescan)
        col.addLayout(head)
        self.chip_row = QHBoxLayout()
        self.chip_row.setSpacing(10)
        col.addLayout(self.chip_row)

        grid = QGridLayout()
        grid.setSpacing(12)
        col.addLayout(grid)

        # ---- 读取
        box, lay = card("读取", "整片读出并保存为 bin 文件。每一块都带 CRC，长度不足不算完成。")
        row = QHBoxLayout()
        row.addWidget(label("保存目录", "muted"))
        self.save_dir = QLineEdit(s.get("save_dir") or self.default_dir())
        self.save_dir.editingFinished.connect(lambda: s.set("save_dir", self.save_dir.text().strip()))
        row.addWidget(self.save_dir, 1)
        row.addWidget(button("选择…", self._pick_save_dir))
        lay.addLayout(row)
        row = QHBoxLayout()
        row.addWidget(label("读取区域", "muted"))
        self.region = QComboBox()
        row.addWidget(self.region, 1)
        lay.addLayout(row)
        self.chk_record = QCheckBox("同时保存读取记录（.json：芯片、ID、CRC32、时间）")
        self.chk_record.setChecked(bool(s.get("save_read_record")))
        self.chk_record.toggled.connect(lambda v: s.set("save_read_record", v))
        lay.addWidget(self.chk_record)
        row = QHBoxLayout()
        self.btn_read = button("完整读取", self._read, "primary")
        self.btn_verify = button("校验文件与芯片", self._verify,
                                 tip="选一个 bin 文件，与芯片当前内容比对。只读，不改动芯片。")
        row.addWidget(self.btn_read)
        row.addWidget(self.btn_verify)
        row.addStretch(1)
        lay.addLayout(row)
        self.read_result = label("", "muted", wrap=True, selectable=True)
        lay.addWidget(self.read_result)
        row = QHBoxLayout()
        self.btn_open_editor = button("在编辑器中打开", lambda: self.ctx.open_in_editor.emit(self.last_read, 0),
                                      "small")
        self.btn_open_dir = button("打开所在目录", self._open_dir, "small")
        row.addWidget(self.btn_open_editor)
        row.addWidget(self.btn_open_dir)
        row.addStretch(1)
        lay.addLayout(row)
        lay.addStretch(1)
        grid.addWidget(box, 0, 0)

        # ---- 写入
        box, lay = card("写入", "把 bin 文件写进芯片。")
        row = QHBoxLayout()
        row.addWidget(label("输入文件", "muted"))
        self.input = QLineEdit()
        self.input.setPlaceholderText("选择要写入的 bin 文件")
        self.input.textChanged.connect(self._update_file_info)
        row.addWidget(self.input, 1)
        row.addWidget(button("选择…", self._pick_input))
        lay.addLayout(row)
        self.file_info = label("", "muted", wrap=True)
        lay.addWidget(self.file_info)
        self.chk_erase = QCheckBox("写入前擦除")
        self.chk_erase.setToolTip("不勾选也可以写入：会先检查目标区域能否直接写（Flash 只能把 1 写成 0）。")
        self.chk_verify = QCheckBox("写入后校验")
        self.chk_bytes = QCheckBox("校验时逐字节回读（更慢，更严格）")
        self.chk_backup = QCheckBox("写入前自动备份将被改动的区域")
        for chk, key in ((self.chk_erase, "erase_before_write"), (self.chk_verify, "verify_after_write"),
                         (self.chk_bytes, "byte_compare"), (self.chk_backup, "backup_before_write")):
            chk.setChecked(bool(s.get(key)))
            chk.toggled.connect(lambda v, key=key: s.set(key, v))
            lay.addWidget(chk)
        self.chk_verify.toggled.connect(self._update_buttons)
        row = QHBoxLayout()
        self.btn_write = button("写入", self._write, "primary")
        row.addWidget(self.btn_write)
        row.addStretch(1)
        lay.addLayout(row)
        lay.addStretch(1)
        grid.addWidget(box, 0, 1)
        grid.setColumnStretch(0, 1)
        grid.setColumnStretch(1, 1)

        # ---- 擦除
        box, lay = card()
        row = QHBoxLayout()
        text = QVBoxLayout()
        text.addWidget(label("擦除与查空", "title"))
        text.addWidget(label("擦除会清空整片芯片，不可恢复。建议先完整读取一份备份。", "muted"))
        row.addLayout(text, 1)
        self.btn_blank = button("查空", self._blank_check, tip="检查芯片是否全为 FF。只读。")
        self.btn_erase = button("擦除整片", self._erase, "danger")
        row.addWidget(self.btn_blank)
        row.addWidget(self.btn_erase)
        lay.addLayout(row)
        col.addWidget(box)

        col.addStretch(1)

        # 进度区固定在页面底部，不随上面的内容滚动；第一次执行操作时才出现
        self.progress = ProgressPanel()
        self.progress.cancel_clicked.connect(self.ctx.cancel_task)
        self.progress.setVisible(False)
        self.body.addWidget(self.progress)
        self.body.addStretch(0)

        self.ctx.task_started.connect(self._task_started)
        self.ctx.task_progress.connect(self.progress.update_snapshot)
        self.ctx.task_finished.connect(lambda _t, state, text: self.progress.finish(state, text))
        self.ctx.use_as_input.connect(self.input.setText)
        self._set_last_read("")

    # ------------------------------------------------------------ 状态

    def _task_started(self, title: str) -> None:
        self.progress.setVisible(True)
        self.progress.start(title)

    def chip(self) -> P.ChipInfo | None:
        return next((c for c in self.ctx.chips if c.slot == self.slot and c.ready), None)

    def on_connection_changed(self) -> None:
        ctx = self.ctx
        if not ctx.connected:
            self.empty.set("尚未连接烧录器",
                           "用 USB 线连接烧录器的 STM32 核心板，在上方选择端口后点「连接」。\n"
                           "没有硬件时可以选择「模拟」设备体验全部流程。")
        elif not ctx.chips:
            if ctx.board is not None and ctx.board.present:
                self.empty.set("扩展板已识别",
                               f"{ctx.board_text}。固件没有报告可烧录的芯片，请确认芯片已经放好。")
            else:
                self.empty.set("没有检测到扩展板", "请确认扩展板已插紧。")
        usable = ctx.connected and bool(ctx.chips)
        self.empty.setVisible(not usable)
        self.scroll.setVisible(usable)
        if not usable:
            self.progress.setVisible(False)

        while self.chip_row.count():
            item = self.chip_row.takeAt(0)
            if item.widget():
                item.widget().deleteLater()
        self.cards = []
        for chip in ctx.chips:
            c = ChipCard(chip)
            c.clicked.connect(self._select)
            self.cards.append(c)
            self.chip_row.addWidget(c, 1)
        ready = [c.slot for c in ctx.chips if c.ready]
        if self.slot not in ready:
            self.slot = ready[0] if ready else 0
        self._select(self.slot)
        self._refresh_notice()

    def _select(self, slot: int) -> None:
        if self.ctx.busy:
            return
        self.slot = slot
        for c in self.cards:
            c.set_selected(c.chip.slot == slot and c.chip.ready)
        chip = self.chip()
        self.region.clear()
        if chip:
            self.region.addItem(f"主存储区（{capacity_text(chip.capacity)}）", 0)
            for r in chip.regions:
                self.region.addItem(f"{r.name}（{format_bytes(r.length)}）", r.region_id)
            parts = [f"已选槽 {chip.slot}：{chip.name}", f"擦除块 {capacity_text(chip.erase_block)}",
                     f"{chip.data_width} 位数据"]
            if chip.bus == P.BUS_SPI_NOR:
                parts.append(f"{chip.addr_bytes} 字节寻址")
            self.chip_detail.setText("  ·  ".join(parts))
        else:
            self.chip_detail.setText("")
        self._update_file_info()
        self._update_buttons()
        self._refresh_notice()

    def _refresh_notice(self) -> None:
        ctx = self.ctx
        chip = self.chip()
        if not ctx.connected or not ctx.chips:
            set_state(self.notice, "", "")
            return
        if chip and chip.addressable < chip.capacity:
            set_state(self.notice, "error",
                      f"{chip.name} 容量 {capacity_text(chip.capacity)}，但固件只用 {chip.addr_bytes} 字节寻址，"
                      f"只能正确访问前 {capacity_text(chip.addressable)}。整片读写已被禁止，请升级固件为 4 字节寻址。")
            return
        if not ctx.supports(P.CAP_CHIP_READ):
            set_state(self.notice, "warn",
                      f"扩展板：{ctx.board_text}。芯片已经识别，但这台烧录器固件还不能读取、写入或擦除。")
            return
        ready = [c for c in ctx.chips if c.ready]
        if ctx.board is not None and not ctx.board.valid:
            set_state(self.notice, "warn",
                      f"扩展板：{ctx.board_text}。请先到「扩展板」页确认板 ID，否则固件可能用错引脚配置。")
        elif not ready:
            set_state(self.notice, "info", "所有槽位都没有识别到芯片。请检查芯片是否放好，然后点「重新识别」。")
        else:
            set_state(self.notice, "", "")

    def on_busy_changed(self, busy: bool) -> None:
        self._update_buttons()

    def _update_buttons(self) -> None:
        ctx = self.ctx
        idle = ctx.connected and not ctx.busy
        chip = self.chip()
        ok = idle and chip is not None
        self.btn_rescan.setEnabled(idle)
        self.btn_read.setEnabled(ok and ctx.supports(P.CAP_CHIP_READ))
        self.btn_verify.setEnabled(ok and ctx.supports(P.CAP_CHIP_READ))
        self.btn_blank.setEnabled(ok and ctx.supports(P.CAP_CHIP_READ))
        can_write = ok and ctx.supports(P.CAP_CHIP_WRITE) and not chip.flags & P.CHIP_F_READ_ONLY
        self.btn_write.setEnabled(bool(can_write and self.input.text().strip()))
        can_erase = ok and ctx.supports(P.CAP_CHIP_ERASE) and chip.erase_block > 0
        self.btn_erase.setEnabled(bool(can_erase))
        self.chk_erase.setEnabled(bool(not ctx.busy and (chip is None or chip.erase_block > 0)))
        self.chk_bytes.setEnabled(not ctx.busy and self.chk_verify.isChecked())
        for w in (self.chk_verify, self.chk_backup, self.chk_record, self.region, self.input, self.save_dir):
            w.setEnabled(not ctx.busy)

    def _update_file_info(self) -> None:
        path = self.input.text().strip()
        chip = self.chip()
        if not path:
            self.file_info.setText("")
        elif not os.path.isfile(path):
            self.file_info.setText("文件不存在。")
        else:
            size = os.path.getsize(path)
            text = f"文件大小 {format_bytes(size)}（{size} 字节）"
            if chip:
                if size > chip.capacity:
                    text += f"，大于芯片容量 {capacity_text(chip.capacity)}，无法写入。"
                elif size < chip.capacity:
                    text += f"，小于芯片容量 {capacity_text(chip.capacity)}，只写文件覆盖的范围。"
                else:
                    text += "，与芯片容量一致。"
            self.file_info.setText(text)
        self._update_buttons()

    def _set_last_read(self, path: str, text: str = "") -> None:
        self.last_read = path
        self.read_result.setText(text)
        self.read_result.setVisible(bool(text))
        self.btn_open_editor.setVisible(bool(path))
        self.btn_open_dir.setVisible(bool(path))

    # ------------------------------------------------------------ 操作

    def _pick_save_dir(self) -> None:
        path = self.pick_dir("选择读出文件的保存目录", self.save_dir.text().strip())
        if path:
            self.save_dir.setText(path)
            self.ctx.settings.set("save_dir", path)

    def _pick_input(self) -> None:
        path = self.pick_open("选择要写入的二进制文件", self.input.text().strip())
        if path:
            self.input.setText(path)

    def _open_dir(self) -> None:
        if self.last_read:
            QDesktopServices.openUrl(QUrl.fromLocalFile(os.path.dirname(self.last_read)))

    def _out_path(self, chip: P.ChipInfo, suffix: str = "") -> str:
        folder = self.save_dir.text().strip() or self.default_dir()
        model = re.sub(r"[^A-Za-z0-9_.-]+", "_", chip.name or "FLASH")
        return os.path.join(folder, f"slot{chip.slot}_{model}_{time.strftime('%Y%m%d_%H%M%S')}{suffix}.bin")

    def _rescan(self) -> None:
        self.ctx.refresh_device()

    def _prepare(self) -> None:
        """烧录操作前让引脚回到安全态，避免诊断页留下的手动电平影响总线。"""
        if self.ctx.pin_manual:
            self.client.pin_safe()
            self.ctx.pin_manual = False

    def _read(self) -> None:
        chip = self.chip()
        if not chip:
            return
        region = self.region.currentData() or 0
        info = next((r for r in chip.regions if r.region_id == region), None)
        suffix = "_" + re.sub(r"[^A-Za-z0-9]+", "_", info.name).strip("_") if info else ""
        path = self._out_path(chip, suffix)
        client, ctx = self.client, self.ctx
        record = self.chk_record.isChecked()
        board_text = ctx.board_text
        what = info.name if info else "主存储区"
        total = info.length if info else chip.capacity
        ctx.log(f"开始读取 槽 {chip.slot} {chip.name} {what}，共 {format_bytes(total)} → {path}")

        def job(task):
            self._prepare()
            result = flows.read_to_file(client, chip, path, progress=task.report, cancel=task.cancel,
                                        region=region, region_length=info.length if info else None)
            warning = None if region else integrity.describe_alias_problem(path)
            if record:
                flows.write_read_record(result, chip, client, board_text)
            return result, warning

        def done(res):
            result, warning = res
            text = f"读取完成：{format_bytes(result.length)}（{result.length} 字节），CRC32 = 0x{result.crc32:08X}"
            ctx.log(f"{text}，文件 {result.path}")
            self._set_last_read(result.path, f"{text}\n{result.path}")
            if warning:
                ctx.log(warning, "warn")
                message(self, "读出内容可能不完整", warning, "warn")
            return text

        self._set_last_read("")
        ctx.run_task("读取", job, on_done=done)

    def _verify(self) -> None:
        chip = self.chip()
        if not chip:
            return
        path = self.pick_open("选择要与芯片比对的文件", self.last_read or self.input.text().strip())
        if not path:
            return
        try:
            with open(path, "rb") as f:
                data = f.read()
            flows.check_range(chip, 0, len(data), "校验")
        except (OSError, flows.FlowError) as exc:
            message(self, "无法校验", str(exc), "error")
            return
        client, ctx = self.client, self.ctx
        byte_compare = self.chk_bytes.isChecked()
        ctx.log(f"开始校验 槽 {chip.slot} {chip.name} 与文件 {path}（{format_bytes(len(data))}）")

        def job(task):
            self._prepare()
            return flows.verify(client, chip, data, 0, task.report, task.cancel, byte_compare=byte_compare)

        def done(mismatch):
            if mismatch:
                text = f"校验不一致。{mismatch}"
                ctx.log(text, "error")
                message(self, "校验不一致", text, "error")
                return "error", text
            text = f"校验一致：芯片前 {format_bytes(len(data))} 与文件相同，CRC32 = 0x{P.crc32(data):08X}"
            ctx.log(text)
            return text

        ctx.run_task("校验", job, on_done=done)

    def _write(self) -> None:
        chip = self.chip()
        path = self.input.text().strip()
        if not chip:
            return
        backup = self._out_path(chip, "_backup") if self.chk_backup.isChecked() else None
        try:
            with open(path, "rb") as f:
                data = f.read()
            plan = flows.plan_write(chip, data, 0, self.chk_erase.isChecked(), self.chk_verify.isChecked(),
                                    self.chk_bytes.isChecked(), backup)
        except (OSError, flows.FlowError) as exc:
            message(self, "无法写入", str(exc), "error")
            return
        details = [
            ("芯片", f"槽 {chip.slot} · {chip.name} · {capacity_text(chip.capacity)}"),
            ("文件", f"{path}\n{format_bytes(len(data))}，CRC32 = 0x{P.crc32(data):08X}"),
            ("步骤", " → ".join(plan.phases)),
        ]
        if backup:
            details.append(("备份到", backup))
        details += plan.notes
        if not confirm(self, "确认写入", "写入会改变芯片内容。", details, "开始写入", danger=True):
            return
        client, ctx = self.client, self.ctx
        ctx.log(f"开始写入 槽 {chip.slot} {chip.name}：{path}（{' → '.join(plan.phases)}）")

        def job(task):
            self._prepare()
            return flows.write(client, chip, plan, task.report, task.cancel, task.log)

        def done(result):
            text = f"写入完成：{format_bytes(result.length)}，CRC32 = 0x{result.crc32:08X}，"
            text += "校验通过。" if result.verified else "未做写入后校验。"
            if result.backup:
                text += f" 备份：{result.backup.path}"
            ctx.log(text)
            return text

        ctx.run_task("写入", job, on_done=done)

    def _erase(self) -> None:
        chip = self.chip()
        if not chip:
            return
        details = [("芯片", f"槽 {chip.slot} · {chip.name} · {capacity_text(chip.capacity)}"),
                   ("范围", f"0x00000000–0x{chip.capacity - 1:08X}（整片）"),
                   "擦除后芯片内容全部变为 FF，无法恢复。请确认已经读取并保存了备份。"]
        if not confirm(self, "确认擦除整片", f"即将擦除槽 {chip.slot} 的 {chip.name}。", details, "擦除",
                       danger=True, type_word="擦除"):
            return
        client, ctx = self.client, self.ctx
        ctx.log(f"开始擦除 槽 {chip.slot} {chip.name} 整片 {capacity_text(chip.capacity)}")

        def job(task):
            self._prepare()
            return flows.erase(client, chip, 0, chip.capacity, task.report, task.cancel)

        def done(result):
            text = f"擦除完成：{format_bytes(result[1])}，逐块查空通过。"
            ctx.log(text)
            return text

        ctx.run_task("擦除", job, on_done=done)

    def _blank_check(self) -> None:
        chip = self.chip()
        if not chip:
            return
        client, ctx = self.client, self.ctx

        def job(task):
            self._prepare()
            return flows.blank_check(client, chip, task.report, task.cancel)

        def done(address):
            if address is None:
                text = f"查空通过：{chip.name} 全片为 FF。"
                ctx.log(text)
                return text
            text = f"芯片不是空的：地址 0x{address:08X} 起有数据。"
            ctx.log(text, "warn")
            return "warn", text

        ctx.run_task("查空", job, on_done=done)
