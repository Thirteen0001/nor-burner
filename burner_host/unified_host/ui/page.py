"""页面基类。新增页面继承它即可得到连接状态、后台任务、日志和文件对话框的统一入口。"""
from __future__ import annotations

import os

from PySide6.QtWidgets import QFileDialog, QScrollArea, QVBoxLayout, QWidget

from .context import AppContext
from .widgets import label


class Page(QWidget):
    #: 导航栏显示的名称
    title = ""
    #: 页面顶部的一句说明
    subtitle = ""
    #: 内容超出窗口时是否整页滚动
    scrollable = True

    def __init__(self, ctx: AppContext) -> None:
        super().__init__()
        self.ctx = ctx
        outer = QVBoxLayout(self)
        outer.setContentsMargins(0, 0, 0, 0)
        body = QWidget()
        self.body = QVBoxLayout(body)
        self.body.setContentsMargins(0, 0, 6, 0)
        self.body.setSpacing(12)
        if self.title:
            self.body.addWidget(label(self.title, "h1"))
        if self.subtitle:
            self.body.addWidget(label(self.subtitle, "muted", wrap=True))
        if self.scrollable:
            area = QScrollArea()
            area.setWidgetResizable(True)
            area.setWidget(body)
            outer.addWidget(area)
        else:
            outer.addWidget(body)
        self.build()
        ctx.connection_changed.connect(self.on_connection_changed)
        ctx.busy_changed.connect(self.on_busy_changed)
        self.on_connection_changed()

    # ---- 子类实现 ----

    def build(self) -> None:
        """创建控件，加到 self.body。"""

    def on_connection_changed(self) -> None:
        """连接、断开或设备信息刷新后调用。"""

    def on_busy_changed(self, busy: bool) -> None:
        """后台任务开始或结束时调用，一般用来禁用按钮。"""

    def on_enter(self) -> None:
        """切换到本页时调用。"""

    def on_leave(self) -> None:
        """离开本页时调用。"""

    # ---- 工具 ----

    @property
    def client(self):
        return self.ctx.client

    def default_dir(self) -> str:
        for key in ("last_dir", "save_dir"):
            path = self.ctx.settings.get(key)
            if path and os.path.isdir(path):
                return path
        desktop = os.path.join(os.path.expanduser("~"), "Desktop")
        return desktop if os.path.isdir(desktop) else os.path.expanduser("~")

    def _remember(self, path: str) -> str:
        if path:
            self.ctx.settings.set("last_dir", path if os.path.isdir(path) else os.path.dirname(path))
        return path

    def pick_open(self, caption: str, start: str = "", filt: str = "二进制文件 (*.bin);;所有文件 (*)") -> str:
        start = start if start and os.path.exists(os.path.dirname(start) or start) else self.default_dir()
        return self._remember(QFileDialog.getOpenFileName(self, caption, start, filt)[0])

    def pick_save(self, caption: str, name: str, filt: str = "二进制文件 (*.bin);;所有文件 (*)") -> str:
        start = name if os.path.isabs(name) else os.path.join(self.default_dir(), name)
        return self._remember(QFileDialog.getSaveFileName(self, caption, start, filt)[0])

    def pick_dir(self, caption: str, start: str = "") -> str:
        return self._remember(QFileDialog.getExistingDirectory(self, caption, start or self.default_dir()))
