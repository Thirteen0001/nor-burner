"""主窗口：侧边导航 + 连接栏 + 页面 + 日志。"""
from __future__ import annotations

import html
import time

from PySide6.QtCore import Qt, QTimer
from PySide6.QtWidgets import (QApplication, QButtonGroup, QCheckBox, QComboBox, QFileDialog, QFrame, QHBoxLayout,
                               QMainWindow, QPlainTextEdit, QPushButton, QStackedWidget, QVBoxLayout, QWidget)

from .. import APP_NAME, __version__
from ..sim.device import SCENARIOS
from . import theme
from .context import AppContext
from .page_board import BoardPage
from .page_burn import BurnPage
from .page_compare import ComparePage
from .page_hex import HexPage
from .widgets import button, confirm, label, restyle

LOG_COLORS = {"info": "text", "warn": "warn", "error": "danger", "device": "muted"}


class MainWindow(QMainWindow):
    def __init__(self, ctx: AppContext) -> None:
        super().__init__()
        self.ctx = ctx
        ctx.window = self
        self.setWindowTitle(f"{APP_NAME} {__version__}")
        self.resize(1320, 880)
        self.setMinimumSize(1100, 700)
        self.pages: dict = {}
        self.nav_buttons: dict = {}
        self.extra_keys: list = []
        self.current_key = ""
        self.log_entries: list = []
        self._ports_signature = None

        root = QWidget()
        root.setObjectName("root")
        self.setCentralWidget(root)
        outer = QHBoxLayout(root)
        outer.setContentsMargins(0, 0, 0, 0)
        outer.setSpacing(0)

        # ---- 侧边栏
        side = QWidget()
        side.setObjectName("sidebar")
        side.setFixedWidth(196)
        self.side = QVBoxLayout(side)
        self.side.setContentsMargins(14, 20, 14, 16)
        self.side.setSpacing(6)
        brand = label(APP_NAME)
        brand.setObjectName("brand")
        sub = label("识别 · 读取 · 写入 · 对比")
        sub.setObjectName("brandSub")
        self.side.addWidget(brand)
        self.side.addWidget(sub)
        self.side.addSpacing(18)
        self.nav_group = QButtonGroup(self)
        self.nav_group.setExclusive(True)
        self.nav_layout = QVBoxLayout()
        self.nav_layout.setSpacing(4)
        self.side.addLayout(self.nav_layout)
        self.side.addStretch(1)
        self.btn_theme = QPushButton()
        self.btn_theme.setObjectName("ghost")
        self.btn_theme.clicked.connect(self._toggle_theme)
        self.side.addWidget(self.btn_theme)
        ver = label(f"版本 {__version__}")
        ver.setObjectName("brandSub")
        self.side.addWidget(ver)
        outer.addWidget(side)

        # ---- 右侧
        right = QVBoxLayout()
        right.setContentsMargins(18, 16, 18, 14)
        right.setSpacing(12)
        outer.addLayout(right, 1)
        right.addWidget(self._build_connection_bar())
        self.stack = QStackedWidget()
        right.addWidget(self.stack, 1)
        right.addWidget(self._build_log())

        for key, cls in (("burn", BurnPage), ("board", BoardPage), ("hex", HexPage), ("compare", ComparePage)):
            self._add_page(key, cls(ctx))

        ctx.connection_changed.connect(self._on_connection_changed)
        ctx.busy_changed.connect(lambda _b: self._update_connection_bar())
        ctx.log_message.connect(self._append_log)
        ctx.navigate.connect(self.show_page)
        ctx.theme_changed.connect(self._apply_theme)
        self._apply_theme(ctx.settings.get("theme"))
        self._refresh_ports()
        self._update_connection_bar()
        self.show_page("burn")
        self._port_timer = QTimer(self)
        self._port_timer.setInterval(2000)
        self._port_timer.timeout.connect(self._auto_refresh_ports)
        self._port_timer.start()
        ctx.log("就绪。连接烧录器的 STM32 USB 口后选择端口并点「连接」。")

    # ------------------------------------------------------------ 页面与导航

    def _add_page(self, key: str, page, title: str = "", index: int = -1) -> None:
        self.pages[key] = page
        self.stack.addWidget(page)
        b = QPushButton(title or page.title)
        b.setObjectName("nav")
        b.setCheckable(True)
        b.setCursor(Qt.CursorShape.PointingHandCursor)
        b.clicked.connect(lambda _c=False, k=key: self.show_page(k))
        self.nav_group.addButton(b)
        self.nav_buttons[key] = b
        if index < 0:
            self.nav_layout.addWidget(b)
        else:
            self.nav_layout.insertWidget(index, b)

    def _remove_page(self, key: str) -> None:
        page = self.pages.pop(key)
        b = self.nav_buttons.pop(key)
        self.nav_group.removeButton(b)
        self.stack.removeWidget(page)
        b.deleteLater()
        page.deleteLater()

    def show_page(self, key: str) -> None:
        if key not in self.pages or key == self.current_key:
            return
        if self.current_key in self.pages:
            self.pages[self.current_key].on_leave()
        self.current_key = key
        self.stack.setCurrentWidget(self.pages[key])
        self.nav_buttons[key].setChecked(True)
        self.pages[key].on_enter()

    def _sync_board_pages(self) -> None:
        """按当前扩展板的板型，增减该板专用的页面。"""
        for key in self.extra_keys:
            if self.current_key == key:
                self.show_page("burn")
            self._remove_page(key)
        self.extra_keys = []
        profile = self.ctx.profile
        if profile is None:
            return
        position = list(self.pages).index("board") + 1
        for i, (title, factory) in enumerate(profile.extra_pages):
            key = f"board{profile.board_id:04X}_{i}"
            self._add_page(key, factory(self.ctx), title, position + i)
            self.extra_keys.append(key)

    # ------------------------------------------------------------ 连接栏

    def _build_connection_bar(self) -> QFrame:
        bar = QFrame()
        bar.setObjectName("card")
        lay = QHBoxLayout(bar)
        lay.setContentsMargins(14, 10, 14, 10)
        lay.setSpacing(10)
        lay.addWidget(label("设备", "muted"))
        self.port = QComboBox()
        self.port.setMinimumWidth(330)
        lay.addWidget(self.port)
        self.btn_ports = button("刷新", self._refresh_ports, tip="重新查找烧录器端口")
        lay.addWidget(self.btn_ports)
        self.chk_other = QCheckBox("显示其他串口")
        self.chk_other.setToolTip("默认只列出 STM32 虚拟串口（VID 0483 / PID 5740）。\n"
                                  "主板 COM1 和 FTDI 调试口始终不会列出。")
        self.chk_other.setChecked(bool(self.ctx.settings.get("show_other_ports")))
        self.chk_other.toggled.connect(self._toggle_other)
        lay.addWidget(self.chk_other)
        self.btn_connect = button("连接", self._toggle_connection, "primary")
        self.btn_connect.setMinimumWidth(84)
        lay.addWidget(self.btn_connect)
        lay.addSpacing(6)
        self.pill = label("未连接")
        self.pill.setProperty("pill", "off")
        lay.addWidget(self.pill)
        self.device_text = label("", "muted")
        lay.addWidget(self.device_text, 1)
        return bar

    def _toggle_other(self, checked: bool) -> None:
        self.ctx.settings.set("show_other_ports", checked)
        self._refresh_ports()

    def _list_ports(self) -> list:
        try:
            from ..transport import list_ports

            return list_ports(self.chk_other.isChecked())
        except Exception as exc:  # 没装 pyserial 等
            self.ctx.log(f"无法列出串口：{exc}", "error")
            return []

    def _auto_refresh_ports(self) -> None:
        if not self.ctx.connected and not self.ctx.busy and not self.port.view().isVisible():
            ports = self._list_ports()
            signature = [p.device for p in ports]
            if signature != self._ports_signature:
                self._refresh_ports(ports)

    def _refresh_ports(self, ports: list | None = None) -> None:
        if ports is None:
            ports = self._list_ports()
        previous = self.port.currentData()
        self._ports_signature = [p.device for p in ports]
        self.port.blockSignals(True)
        self.port.clear()
        for p in ports:
            suffix = "" if p.kind == "burner" else "（其他串口）"
            self.port.addItem(f"{p.label}{suffix}", ("serial", p.device))
        if not ports:
            self.port.addItem("未发现烧录器（STM32 虚拟串口 0483:5740）", None)
        self.port.insertSeparator(self.port.count())
        for key, (title, *_rest) in SCENARIOS.items():
            self.port.addItem(title, ("sim", key))
        index = self.port.findData(previous) if previous else -1
        self.port.setCurrentIndex(index if index >= 0 else 0)
        self.port.blockSignals(False)

    def _toggle_connection(self) -> None:
        if self.ctx.connected:
            self.ctx.disconnect_device()
            return
        target = self.port.currentData()
        if not target:
            self.ctx.log("没有可连接的端口。请确认 USB 线接在 STM32 核心板的 USB 口（不是 FTDI 调试口），"
                         "然后点「刷新」。", "warn")
            return
        self.ctx.log(f"正在连接 {self.port.currentText()} …")
        self.ctx.connect_to(*target)

    def _on_connection_changed(self) -> None:
        self._sync_board_pages()
        self._update_connection_bar()
        if not self.ctx.connected:
            self._refresh_ports()
        elif self.ctx.target:
            for index in range(self.port.count()):
                data = self.port.itemData(index)
                if data is not None and tuple(data) == tuple(self.ctx.target):
                    self.port.setCurrentIndex(index)
                    break

    def _update_connection_bar(self) -> None:
        ctx = self.ctx
        self.btn_connect.setText("断开" if ctx.connected else "连接")
        self.btn_connect.setProperty("kind", "" if ctx.connected else "primary")
        restyle(self.btn_connect)
        self.btn_connect.setEnabled(not ctx.busy)
        for w in (self.port, self.btn_ports, self.chk_other):
            w.setEnabled(not ctx.connected and not ctx.busy)
        if not ctx.connected:
            self.pill.setText("连接中…" if ctx.busy else "未连接")
            self.pill.setProperty("pill", "off")
            self.device_text.setText("")
        else:
            self.pill.setText("已连接")
            self.pill.setProperty("pill", "on")
            if ctx.legacy:
                self.device_text.setText(f"扩展板 {ctx.board_text}  ·  固件暂不能读写芯片")
            else:
                self.device_text.setText(f"固件 {ctx.info.fw_version}  ·  扩展板 {ctx.board_text}")
        restyle(self.pill)

    # ------------------------------------------------------------ 日志

    def _build_log(self) -> QFrame:
        box = QFrame()
        box.setObjectName("card")
        lay = QVBoxLayout(box)
        lay.setContentsMargins(14, 8, 14, 10)
        lay.setSpacing(6)
        head = QHBoxLayout()
        head.addWidget(label("日志", "title"))
        head.addStretch(1)
        head.addWidget(button("清空", self._clear_log, "small"))
        head.addWidget(button("导出…", self._export_log, "small"))
        self.btn_fold = button("收起", self._fold_log, "small")
        head.addWidget(self.btn_fold)
        lay.addLayout(head)
        self.log_view = QPlainTextEdit()
        self.log_view.setObjectName("log")
        self.log_view.setReadOnly(True)
        self.log_view.setMaximumBlockCount(5000)
        self.log_view.setFixedHeight(128)
        lay.addWidget(self.log_view)
        return box

    def _append_log(self, level: str, text: str) -> None:
        entry = (time.strftime("%H:%M:%S"), level, text)
        self.log_entries.append(entry)
        del self.log_entries[:-5000]
        self._render_log(entry)

    def _render_log(self, entry: tuple) -> None:
        stamp, level, text = entry
        name = self.ctx.settings.get("theme")
        col = theme.color(name, LOG_COLORS.get(level, "text"))
        muted = theme.color(name, "muted")
        prefix = "设备 › " if level == "device" else ""
        body = html.escape(prefix + text).replace("\n", "<br>")
        self.log_view.appendHtml(f'<span style="color:{muted}">{stamp}</span>&nbsp;&nbsp;'
                                 f'<span style="color:{col}">{body}</span>')
        bar = self.log_view.verticalScrollBar()
        bar.setValue(bar.maximum())

    def _clear_log(self) -> None:
        self.log_entries.clear()
        self.log_view.clear()

    def _fold_log(self) -> None:
        hidden = self.log_view.isVisible()
        self.log_view.setVisible(not hidden)
        self.btn_fold.setText("展开" if hidden else "收起")

    def _export_log(self) -> None:
        path = QFileDialog.getSaveFileName(self, "导出日志", f"burner_log_{time.strftime('%Y%m%d_%H%M%S')}.txt",
                                           "文本文件 (*.txt)")[0]
        if path:
            with open(path, "w", encoding="utf-8") as f:
                f.write(self.log_view.toPlainText())
            self.ctx.log(f"日志已导出到 {path}")

    # ------------------------------------------------------------ 主题与关闭

    def _apply_theme(self, name: str) -> None:
        theme.apply(QApplication.instance(), name)
        self.log_view.clear()  # 日志文字的颜色跟主题走，换主题后重画
        for entry in self.log_entries:
            self._render_log(entry)
        self.btn_theme.setText("切换到浅色主题" if name == "dark" else "切换到深色主题")

    def _toggle_theme(self) -> None:
        self.ctx.set_theme("light" if self.ctx.settings.get("theme") == "dark" else "dark")

    def closeEvent(self, event) -> None:  # noqa: N802
        if not self.pages["hex"].confirm_discard():
            event.ignore()
            return
        if self.ctx.busy:
            if not confirm(self, "正在执行操作", "现在退出会取消正在进行的操作。写入或擦除被中断后，芯片内容可能不完整。",
                           ok_text="取消操作并退出", danger=True):
                event.ignore()
                return
            self.ctx.cancel_task()
            self.ctx.wait_idle()
        self.ctx.disconnect_device()  # 断开前发送 SAFE
        event.accept()
