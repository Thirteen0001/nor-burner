"""各页面共用的小部件。"""
from __future__ import annotations

from PySide6.QtCore import Qt, Signal
from PySide6.QtWidgets import (QDialog, QDialogButtonBox, QFrame, QGridLayout, QHBoxLayout, QLabel,
                               QLineEdit, QProgressBar, QPushButton, QVBoxLayout, QWidget)

from ..progress import Snapshot, format_duration


def restyle(widget: QWidget) -> None:
    """动态属性变了以后让样式表重新生效。"""
    widget.style().unpolish(widget)
    widget.style().polish(widget)


def label(text: str = "", role: str = "", wrap: bool = False, selectable: bool = False) -> QLabel:
    w = QLabel(text)
    if role:
        w.setProperty("role", role)
    w.setWordWrap(wrap)
    if selectable:
        w.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
    return w


def button(text: str, on_click=None, kind: str = "", tip: str = "") -> QPushButton:
    b = QPushButton(text)
    if kind:
        b.setProperty("kind", kind)
    if tip:
        b.setToolTip(tip)
    if on_click:
        b.clicked.connect(lambda _checked=False: on_click())
    b.setCursor(Qt.CursorShape.PointingHandCursor)
    return b


def hline() -> QFrame:
    f = QFrame()
    f.setObjectName("line")
    return f


def card(title: str = "", subtitle: str = "") -> tuple:
    """返回 (卡片, 内容布局)。"""
    frame = QFrame()
    frame.setObjectName("card")
    lay = QVBoxLayout(frame)
    lay.setContentsMargins(16, 14, 16, 14)
    lay.setSpacing(10)
    if title:
        lay.addWidget(label(title, "title"))
    if subtitle:
        lay.addWidget(label(subtitle, "muted", wrap=True))
    return frame, lay


def set_state(lbl: QLabel, state: str, text: str) -> None:
    """state: ok / error / warn / info；空字符串表示隐藏。"""
    lbl.setProperty("state", state)
    lbl.setText(text)
    lbl.setVisible(bool(state))
    restyle(lbl)
    lbl.updateGeometry()


def banner() -> QLabel:
    lbl = label("", wrap=True, selectable=True)
    lbl.setVisible(False)
    return lbl


class Tile(QFrame):
    """一小块数据：上面是说明，下面是数值。"""

    def __init__(self, caption: str, mono: bool = False) -> None:
        super().__init__()
        self.setObjectName("tile")
        lay = QVBoxLayout(self)
        lay.setContentsMargins(12, 8, 12, 8)
        lay.setSpacing(2)
        lay.addWidget(label(caption, "caption"))
        self.value = label("--", "value")
        if mono:
            self.value.setStyleSheet("font-family: 'Cascadia Mono','Consolas','DejaVu Sans Mono';")
        lay.addWidget(self.value)

    def set(self, text: str) -> None:
        self.value.setText(text)


class ProgressPanel(QFrame):
    """进度区：大号百分比、进度条、阶段、已完成/总量、速度、剩余时间、当前地址。"""

    cancel_clicked = Signal()

    def __init__(self) -> None:
        super().__init__()
        self.setObjectName("card")
        lay = QVBoxLayout(self)
        lay.setContentsMargins(16, 14, 16, 14)
        lay.setSpacing(10)

        top = QHBoxLayout()
        self.percent = label("0.0%", "percent")
        self.percent.setMinimumWidth(150)
        top.addWidget(self.percent)
        mid = QVBoxLayout()
        mid.setSpacing(6)
        self.phase = label("空闲", "title")
        self.bar = QProgressBar()
        self.bar.setRange(0, 1000)
        self.bar.setTextVisible(False)
        mid.addStretch(1)
        mid.addWidget(self.phase)
        mid.addWidget(self.bar)
        mid.addStretch(1)
        top.addLayout(mid, 1)
        self.cancel = button("取消", self.cancel_clicked.emit, "danger")
        self.cancel.setEnabled(False)
        top.addSpacing(12)
        top.addWidget(self.cancel, 0, Qt.AlignmentFlag.AlignVCenter)
        lay.addLayout(top)

        tiles = QHBoxLayout()
        tiles.setSpacing(10)
        self.t_amount = Tile("已完成 / 总量")
        self.t_speed = Tile("速度")
        self.t_eta = Tile("剩余时间")
        self.t_addr = Tile("当前地址", mono=True)
        self.t_overall = Tile("总进度")
        self.t_elapsed = Tile("已用时间")
        for t in (self.t_amount, self.t_speed, self.t_eta, self.t_addr, self.t_overall, self.t_elapsed):
            tiles.addWidget(t, 1)
        lay.addLayout(tiles)

        self.result = banner()
        lay.addWidget(self.result)

    def start(self, title: str) -> None:
        self.percent.setText("0.0%")
        self.bar.setValue(0)
        self.phase.setText(title)
        for t in (self.t_amount, self.t_speed, self.t_eta, self.t_addr, self.t_overall, self.t_elapsed):
            t.set("--")
        self.cancel.setEnabled(True)
        set_state(self.result, "", "")

    def update_snapshot(self, s: Snapshot) -> None:
        self.percent.setText(s.percent_text)
        self.bar.setValue(int(round(s.percent * 10)))
        self.phase.setText(f"阶段 {s.step}/{s.steps} · {s.phase}" if s.steps > 1 else s.phase)
        self.t_amount.set(s.amount_text)
        self.t_speed.set(s.speed_text)
        self.t_eta.set(s.eta_text)
        self.t_addr.set(f"0x{s.address:08X}")
        self.t_overall.set(s.overall_text)
        self.t_elapsed.set(format_duration(s.elapsed))

    def finish(self, state: str, text: str) -> None:
        self.cancel.setEnabled(False)
        if state == "ok":
            self.percent.setText("100.0%")
            self.bar.setValue(1000)
            self.t_eta.set("00:00")
            self.t_overall.set("100.0%")
        self.phase.setText({"ok": "已完成", "warn": "已结束", "error": "失败"}.get(state, "空闲"))
        set_state(self.result, state, text)


class EmptyState(QFrame):
    """没有内容可显示时的提示：说明现状和下一步。"""

    def __init__(self, title: str, hint: str) -> None:
        super().__init__()
        self.setObjectName("card")
        lay = QVBoxLayout(self)
        lay.setContentsMargins(24, 40, 24, 40)
        lay.setSpacing(10)
        self.title = label(title, "h1")
        self.title.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.hint = label(hint, "muted", wrap=True)
        self.hint.setAlignment(Qt.AlignmentFlag.AlignCenter)
        lay.addWidget(self.title)
        lay.addWidget(self.hint)

    def set(self, title: str, hint: str) -> None:
        self.title.setText(title)
        self.hint.setText(hint)


def confirm(parent, title: str, text: str, details: list | None = None, ok_text: str = "确定",
            danger: bool = False, type_word: str = "") -> bool:
    """确认框。type_word 非空时必须输入这个词才能继续（用于不可恢复的操作）。"""
    dlg = QDialog(parent)
    dlg.setWindowTitle(title)
    dlg.setMinimumWidth(520)
    lay = QVBoxLayout(dlg)
    lay.setContentsMargins(22, 20, 22, 18)
    lay.setSpacing(12)
    lay.addWidget(label(title, "h1"))
    lay.addWidget(label(text, wrap=True))
    if details:
        box = QFrame()
        box.setObjectName("tile")
        grid = QGridLayout(box)
        grid.setContentsMargins(12, 10, 12, 10)
        grid.setHorizontalSpacing(14)
        row = 0
        for item in details:
            if isinstance(item, tuple):
                grid.addWidget(label(item[0], "muted"), row, 0, Qt.AlignmentFlag.AlignTop)
                grid.addWidget(label(item[1], wrap=True, selectable=True), row, 1)
            else:
                note = label(item, wrap=True)
                note.setProperty("state", "warn")
                grid.addWidget(note, row, 0, 1, 2)
            row += 1
        grid.setColumnStretch(1, 1)
        lay.addWidget(box)
    edit = None
    if type_word:
        lay.addWidget(label(f"此操作不可恢复。请输入「{type_word}」确认：", "muted"))
        edit = QLineEdit()
        lay.addWidget(edit)
    buttons = QDialogButtonBox()
    ok = button(ok_text, kind="danger" if danger else "primary")
    cancel = button("取消")
    buttons.addButton(ok, QDialogButtonBox.ButtonRole.AcceptRole)
    buttons.addButton(cancel, QDialogButtonBox.ButtonRole.RejectRole)
    buttons.accepted.connect(dlg.accept)
    buttons.rejected.connect(dlg.reject)
    lay.addWidget(buttons)
    if edit is not None:
        ok.setEnabled(False)
        edit.textChanged.connect(lambda t: ok.setEnabled(t.strip() == type_word))
        edit.setFocus()
    else:
        cancel.setDefault(True)
    return dlg.exec() == QDialog.DialogCode.Accepted


def message(parent, title: str, text: str, state: str = "info") -> None:
    dlg = QDialog(parent)
    dlg.setWindowTitle(title)
    dlg.setMinimumWidth(460)
    lay = QVBoxLayout(dlg)
    lay.setContentsMargins(22, 20, 22, 18)
    lay.setSpacing(12)
    lay.addWidget(label(title, "h1"))
    body = label(text, wrap=True, selectable=True)
    body.setProperty("state", state)
    lay.addWidget(body)
    row = QHBoxLayout()
    row.addStretch(1)
    ok = button("知道了", dlg.accept, "primary")
    row.addWidget(ok)
    lay.addLayout(row)
    dlg.exec()
