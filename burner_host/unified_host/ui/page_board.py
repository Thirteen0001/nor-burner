"""扩展板页：识别板型，读取板载 EEPROM，以及受保护的板 ID 写入。"""
from __future__ import annotations

import os
import time

from PySide6.QtWidgets import QComboBox, QGridLayout, QHBoxLayout, QPlainTextEdit

from .. import boards, eeprom
from .. import protocol as P
from .page import Page
from .widgets import EmptyState, banner, button, card, confirm, label, message, set_state


def hexdump(data: bytes, width: int = 16) -> str:
    lines = []
    for off in range(0, len(data), width):
        chunk = data[off:off + width]
        text = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
        lines.append(f"{off:04X}  {' '.join(f'{b:02X}' for b in chunk):<{width * 3}} {text}")
    return "\n".join(lines)


class BoardPage(Page):
    title = "扩展板"
    subtitle = "烧录器靠扩展板上的 EEPROM（24C02）识别板型。本软件只在你明确确认后才会写 EEPROM，从不自动改写板 ID。"

    def build(self) -> None:
        self.dump: bytes = b""
        self.empty = EmptyState("尚未连接烧录器", "")
        self.body.addWidget(self.empty)

        self.info_card, lay = card("板型识别")
        grid = QGridLayout()
        grid.setHorizontalSpacing(18)
        grid.setVerticalSpacing(8)
        self.fields = {}
        for row, (key, caption) in enumerate((("name", "板型"), ("id", "板型 ID"), ("ver", "描述符版本"),
                                              ("state", "状态"), ("raw", "描述符原始数据"))):
            grid.addWidget(label(caption, "muted"), row, 0)
            value = label("--", "mono" if key == "raw" else "", wrap=True, selectable=True)
            self.fields[key] = value
            grid.addWidget(value, row, 1)
        grid.setColumnStretch(1, 1)
        lay.addLayout(grid)
        self.state = banner()
        lay.addWidget(self.state)
        lay.addWidget(label("已登记的板型：" + "，".join(f"{p.id_text} = {p.name}" for p in boards.all_profiles()),
                            "caption", wrap=True))
        self.body.addWidget(self.info_card)

        self.eeprom_card, lay = card("EEPROM 内容", "读取是只读操作。")
        row = QHBoxLayout()
        self.btn_read = button("读取 EEPROM", self._read, "primary")
        self.btn_save = button("保存为文件…", self._save)
        row.addWidget(self.btn_read)
        row.addWidget(self.btn_save)
        row.addStretch(1)
        lay.addLayout(row)
        self.view = QPlainTextEdit()
        self.view.setObjectName("dump")
        self.view.setReadOnly(True)
        self.view.setPlaceholderText("点「读取 EEPROM」显示全部内容。")
        self.view.setMinimumHeight(220)
        lay.addWidget(self.view)
        self.body.addWidget(self.eeprom_card)

        self.write_card, lay = card(
            "写入板 ID（谨慎）",
            "只在新做的扩展板首次写入，或板 ID 损坏需要修复时使用。写错板型会让烧录器用错误的引脚配置。"
            "写入前会自动把当前 EEPROM 全部内容备份到保存目录。")
        row = QHBoxLayout()
        row.addWidget(label("板型", "muted"))
        self.pick = QComboBox()
        for p in boards.all_profiles():
            self.pick.addItem(f"{p.id_text} · {p.name}", p.board_id)
        row.addWidget(self.pick, 1)
        self.btn_write = button("写入板 ID…", self._write_id, "danger")
        self.btn_restore = button("从文件恢复 EEPROM…", self._restore, "danger")
        row.addWidget(self.btn_write)
        row.addWidget(self.btn_restore)
        lay.addLayout(row)
        self.body.addWidget(self.write_card)
        self.body.addStretch(1)

    def on_connection_changed(self) -> None:
        ctx = self.ctx
        usable = ctx.connected and ctx.board is not None
        if not ctx.connected:
            self.empty.set("尚未连接烧录器", "连接后这里显示扩展板的板型和 EEPROM 内容。")
        elif ctx.board is None and any(c.ready for c in ctx.chips):
            names = "、".join(c.name or f"槽 {c.slot}" for c in ctx.chips if c.ready)
            self.empty.set("板 ID 没有读到",
                           f"芯片已经识别（{names}）。扩展板的 EEPROM 板 ID 这次没有返回，断开后重新连接再读一次。")
        elif ctx.board is None:
            self.empty.set("没有读到扩展板信息", "烧录器没有报告板型。请确认扩展板已插紧，然后点烧录页的「重新识别」。")
        self.empty.setVisible(not usable)
        for w in (self.info_card, self.eeprom_card, self.write_card):
            w.setVisible(usable)
        if usable:
            b = ctx.board
            raw_known = len(b.raw) >= eeprom.DESC_SIZE
            desc = eeprom.parse(b.raw) if raw_known else None
            self.fields["raw"].setText(
                " ".join(f"{x:02X}" for x in b.raw) if raw_known else "固件没有返回描述符原始字节")
            if b.valid:
                self.fields["name"].setText(f"{ctx.profile.name}  {ctx.profile.summary}")
                self.fields["id"].setText(f"{b.board_id:04X}")
                self.fields["ver"].setText(str(b.version) if b.version else "--")
                self.fields["state"].setText("描述符有效，CRC 正确" if raw_known else "板型已识别")
                known = b.board_id in boards.REGISTRY
                if ctx.legacy:
                    text = f"已识别扩展板 {ctx.profile.name}。"
                    text += "" if known else "本软件没有登记这个板型，按通用方式处理。"
                    text += "这台固件只报告板型，不能读出或改写整片 EEPROM。"
                    set_state(self.state, "ok" if known else "warn", text)
                elif known:
                    set_state(self.state, "ok", "板 ID 有效。")
                else:
                    set_state(self.state, "warn", "板 ID 有效，但本软件没有登记这个板型，按通用方式处理。")
            else:
                self.fields["name"].setText("无法识别")
                self.fields["id"].setText(f"{desc.board_id:04X}" if desc and desc.board_id else "--")
                self.fields["ver"].setText("--")
                if not b.present:
                    self.fields["state"].setText("EEPROM 无应答")
                    set_state(self.state, "error", "没有检测到扩展板。请确认扩展板已插紧。")
                elif b.blank:
                    self.fields["state"].setText("EEPROM 为空，尚未写入板 ID")
                    set_state(self.state, "warn", "扩展板在位，但 EEPROM 还没有板 ID。确认板型后可在下方写入。")
                else:
                    self.fields["state"].setText(desc.reason if desc else "板 ID 无效")
                    set_state(self.state, "warn", "板 ID 无效。确认板型后可在下方手动写入。")
            if ctx.legacy:
                self.view.setPlaceholderText("这台固件只报告板型编号，不能读出整片 EEPROM。")
            else:
                self.view.setPlaceholderText("点「读取 EEPROM」显示全部内容。")
        if not ctx.connected:
            self.dump = b""
            self.view.setPlainText("")
        self.on_busy_changed(ctx.busy)

    def on_busy_changed(self, busy: bool) -> None:
        idle = self.ctx.connected and not busy
        can_read = idle and not self.ctx.legacy
        self.btn_read.setEnabled(can_read)
        self.btn_read.setToolTip("" if can_read or busy else "这台固件只报告板型，不能读出整片 EEPROM。")
        self.btn_save.setEnabled(bool(self.dump))
        can_write = idle and self.ctx.supports(P.CAP_EEPROM_WRITE) and self.ctx.board is not None \
            and self.ctx.board.present
        self.btn_write.setEnabled(can_write)
        self.btn_restore.setEnabled(can_write)
        if self.ctx.legacy:
            tip = "这台固件没有安全的 EEPROM 写入命令。EEID 会直接覆盖板 ID，本软件不会发送。"
            self.btn_write.setToolTip(tip)
            self.btn_restore.setToolTip(tip)

    @staticmethod
    def _read_all(client, size: int) -> bytes:
        data = b""
        while len(data) < size:
            data += client.eeprom_read(len(data), min(64, size - len(data)))
        return data

    def _read(self) -> None:
        client, size = self.client, self.ctx.board.eeprom_size

        def done(data):
            self.dump = data
            self.view.setPlainText(hexdump(data))
            self.ctx.log(f"已读取 EEPROM {len(data)} 字节，CRC32 = 0x{P.crc32(data):08X}")
            self.on_busy_changed(False)

        self.ctx.run_task("读取 EEPROM", lambda task: self._read_all(client, size), on_done=done, quiet=True)

    def _save(self) -> None:
        path = self.pick_save("保存 EEPROM 内容", "eeprom.bin")
        if path:
            with open(path, "wb") as f:
                f.write(self.dump)
            self.ctx.log(f"EEPROM 内容已保存到 {path}")

    def _backup_path(self) -> str:
        folder = self.ctx.settings.get("save_dir") or self.default_dir()
        return os.path.join(folder, f"eeprom_backup_{time.strftime('%Y%m%d_%H%M%S')}.bin")

    def _write(self, offset: int, data: bytes, what: str) -> None:
        """备份 → 写入 → 回读比对 → 刷新。只由下面两个带确认的入口调用。"""
        client, ctx = self.client, self.ctx
        size = ctx.board.eeprom_size
        backup = self._backup_path()

        def job(task):
            before = self._read_all(client, size)
            os.makedirs(os.path.dirname(backup), exist_ok=True)
            with open(backup, "wb") as f:
                f.write(before)
            task.log(f"写入前的 EEPROM 内容已备份到 {backup}")
            client.eeprom_write(offset, data)
            after = self._read_all(client, size)
            if after[offset:offset + len(data)] != data:
                raise RuntimeError("回读内容与写入内容不一致")
            return after

        def done(after):
            self.dump = after
            self.view.setPlainText(hexdump(after))
            ctx.log(f"{what}完成，回读一致。")
            ctx.refresh_device()

        ctx.run_task(what, job, on_done=done, quiet=True)

    def _write_id(self) -> None:
        board_id = self.pick.currentData()
        new = eeprom.build(board_id)
        old = self.ctx.board.raw
        if old == new:
            message(self, "无需写入", "EEPROM 里已经是这个板 ID。")
            return
        details = [
            ("当前内容", " ".join(f"{b:02X}" for b in old) + f"\n{self.ctx.board_text}"),
            ("写入后", " ".join(f"{b:02X}" for b in new) + f"\n{boards.lookup(board_id).name}（{board_id:04X}）"),
            ("备份", self._backup_path()),
        ]
        if self.ctx.board.valid:
            details.append("这块扩展板已经有有效的板 ID，写入会覆盖它。")
        if confirm(self, "确认写入板 ID", "即将改写扩展板 EEPROM 的前 16 字节。", details, "写入",
                   danger=True, type_word="写入"):
            self._write(0, new, "写入板 ID")

    def _restore(self) -> None:
        path = self.pick_open("选择 EEPROM 备份文件")
        if not path:
            return
        with open(path, "rb") as f:
            data = f.read()
        size = self.ctx.board.eeprom_size
        if len(data) != size:
            message(self, "无法恢复", f"文件大小 {len(data)} 字节，EEPROM 为 {size} 字节，必须一致。", "error")
            return
        d = eeprom.parse(data)
        details = [("文件", path),
                   ("文件中的板 ID", f"{d.board_id:04X}" if d.valid else f"无效（{d.reason}）"),
                   ("备份", self._backup_path())]
        if not d.valid:
            details.append("这个文件里没有有效的板 ID，写入后烧录器将无法识别这块扩展板。")
        if confirm(self, "确认恢复 EEPROM", f"即将用文件内容覆盖整片 EEPROM（{size} 字节）。", details, "恢复",
                   danger=True, type_word="恢复"):
            self._write(0, data, "恢复 EEPROM")
