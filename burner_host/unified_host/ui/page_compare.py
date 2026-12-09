"""文件对比页：左右并排打开两个 bin，差异标红，可跳到下一处。"""
from __future__ import annotations

import bisect
import os

from PySide6.QtCore import QAbstractTableModel, QEvent, QModelIndex, QTimer, Qt, QSize
from PySide6.QtGui import QColor, QFont, QFontMetrics, QKeySequence, QPainter, QShortcut
from PySide6.QtWidgets import (QAbstractItemView, QFrame, QHBoxLayout, QHeaderView, QLineEdit, QSplitter,
                               QStyledItemDelegate, QStyle, QTableView, QVBoxLayout)

from .. import compare
from ..progress import format_bytes
from . import theme
from .context import Worker, describe_error
from .page import Page
from .widgets import banner, button, card, label, message, set_state

COLS = 16
ASCII_ROLE = Qt.ItemDataRole.UserRole + 1


def _ascii_char(byte: int) -> str:
    return chr(byte) if 32 <= byte < 127 else "."


class SideModel(QAbstractTableModel):
    def __init__(self) -> None:
        super().__init__()
        self.buf = b""
        self.total = 0
        self.starts: list = []
        self.ends: list = []
        self.colors: dict = {}
        self.font = QFont()
        self.set_theme("light")

    def set_theme(self, name: str) -> None:
        self.colors = {k: QColor(theme.color(name, k)) for k in ("diff", "muted", "text")}
        self.font = QFont("Cascadia Mono")
        self.font.setStyleHint(QFont.StyleHint.Monospace)
        self.font.setFamilies(["Cascadia Mono", "Consolas", "DejaVu Sans Mono", "WenQuanYi Micro Hei Mono"])
        if self.rowCount():
            self.dataChanged.emit(self.index(0, 0), self.index(self.rowCount() - 1, COLS),
                                  [Qt.ItemDataRole.BackgroundRole, Qt.ItemDataRole.ForegroundRole, ASCII_ROLE])

    def set_bytes(self, data: bytes, total: int, ranges: list) -> None:
        self.beginResetModel()
        self.buf = data
        self.total = total
        self.starts = [start for start, _end in ranges]
        self.ends = [end for _start, end in ranges]
        self.endResetModel()

    def is_diff(self, off: int) -> bool:
        i = bisect.bisect_right(self.starts, off) - 1
        return i >= 0 and off <= self.ends[i]

    def rowCount(self, parent=QModelIndex()) -> int:  # noqa: N802
        return 0 if parent.isValid() else (self.total + COLS - 1) // COLS

    def columnCount(self, parent=QModelIndex()) -> int:  # noqa: N802
        return 0 if parent.isValid() else COLS + 1

    def data(self, index: QModelIndex, role=Qt.ItemDataRole.DisplayRole):
        row, col = index.row(), index.column()
        base = row * COLS
        if col == COLS:
            if role == ASCII_ROLE:
                cells = []
                for off in range(base, base + COLS):
                    if off >= self.total:
                        break
                    if off >= len(self.buf):
                        cells.append((" ", True))
                    else:
                        cells.append((_ascii_char(self.buf[off]), self.is_diff(off)))
                return cells
            if role == Qt.ItemDataRole.FontRole:
                return self.font
            return ""
        off = base + col
        if off >= self.total:
            return None
        missing = off >= len(self.buf)
        diff = self.is_diff(off)
        if role == Qt.ItemDataRole.DisplayRole:
            return "" if missing else f"{self.buf[off]:02X}"
        if role == Qt.ItemDataRole.TextAlignmentRole:
            return int(Qt.AlignmentFlag.AlignCenter)
        if role == Qt.ItemDataRole.FontRole:
            return self.font
        if role == Qt.ItemDataRole.BackgroundRole and diff:
            return self.colors["diff"]
        if role == Qt.ItemDataRole.ForegroundRole:
            if missing:
                return self.colors["muted"]
            return self.colors["muted"] if self.buf[off] == 0xFF else self.colors["text"]
        return None

    def headerData(self, section, orientation, role=Qt.ItemDataRole.DisplayRole):  # noqa: N802
        if role == Qt.ItemDataRole.DisplayRole:
            if orientation == Qt.Orientation.Horizontal:
                return "ASCII" if section == COLS else f"{section:02X}"
            return f"{section * COLS:08X}"
        if role == Qt.ItemDataRole.FontRole:
            return self.font
        return None


class AsciiDelegate(QStyledItemDelegate):
    def paint(self, painter: QPainter, option, index) -> None:  # noqa: N802
        painter.save()
        font = index.data(Qt.ItemDataRole.FontRole) or option.font
        painter.setFont(font)
        selected = bool(option.state & QStyle.StateFlag.State_Selected)
        painter.fillRect(option.rect, option.palette.highlight() if selected else option.palette.base())
        cells = index.data(ASCII_ROLE) or []
        model = index.model()
        diff_color = model.colors.get("diff", QColor("#E5645F"))
        text_color = option.palette.highlightedText().color() if selected else model.colors.get("text", option.palette.text().color())
        metrics = painter.fontMetrics()
        char_w = max(metrics.horizontalAdvance("M"), 1)
        x = option.rect.x() + 4
        for char, diff in cells:
            if diff and not selected:
                painter.fillRect(x, option.rect.y() + 2, char_w, option.rect.height() - 4, diff_color)
            painter.setPen(text_color)
            painter.drawText(x, option.rect.y(), char_w, option.rect.height(), int(Qt.AlignmentFlag.AlignCenter), char)
            x += char_w
        painter.restore()

    def sizeHint(self, option, index) -> QSize:  # noqa: N802
        return QSize(COLS * 12 + 8, 24)


class ComparePage(Page):
    title = "文件对比"
    subtitle = "左右各打开一个 bin。不同的字节标红，两侧都显示十六进制和 ASCII，可以跳到上一处或下一处差异。"
    scrollable = False

    def build(self) -> None:
        self.ranges: list = []
        self.diff_index = -1
        self.worker: Worker | None = None
        self._syncing = False
        self._fitting = True

        box, lay = card()
        self.file_a = self._file_row(lay, "左侧文件")
        self.file_b = self._file_row(lay, "右侧文件")
        row = QHBoxLayout()
        self.btn_prev = button("上一处差异", lambda: self._step(-1), "small")
        self.btn_next = button("下一处差异", lambda: self._step(1), "primary")
        self.nav_info = label("选择左右两个文件后开始对比。", "muted")
        row.addWidget(self.btn_prev)
        row.addWidget(self.btn_next)
        row.addWidget(self.nav_info, 1)
        lay.addLayout(row)
        self.body.addWidget(box)

        self.verdict = banner()
        self.body.addWidget(self.verdict)

        self.model_a = SideModel()
        self.model_b = SideModel()
        self.view_a, pane_a, self.meta_a = self._pane("左侧", self.model_a)
        self.view_b, pane_b, self.meta_b = self._pane("右侧", self.model_b)
        split = QSplitter()
        split.addWidget(pane_a)
        split.addWidget(pane_b)
        split.setSizes([1, 1])
        self.body.addWidget(split, 1)

        self._bind_scroll(self.view_a, self.view_b)
        self._bind_scroll(self.view_b, self.view_a)
        QShortcut(QKeySequence(Qt.Key.Key_F7), self, lambda: self._step(1))
        QShortcut(QKeySequence("Shift+F7"), self, lambda: self._step(-1))
        self.ctx.theme_changed.connect(self._apply_theme)
        self._fitting = False
        self._apply_theme(self.ctx.settings.get("theme"))
        self._update_nav()
        QTimer.singleShot(0, self._fit_columns)

    def _file_row(self, lay, caption: str) -> QLineEdit:
        row = QHBoxLayout()
        row.addWidget(label(caption, "muted"))
        edit = QLineEdit()
        edit.setPlaceholderText("选择 bin 文件")
        row.addWidget(edit, 1)
        row.addWidget(button("打开…", lambda: self._pick(edit, caption)))
        lay.addLayout(row)
        return edit

    def _pane(self, caption: str, model: SideModel):
        pane = QFrame()
        pane.setObjectName("card")
        col = QVBoxLayout(pane)
        col.setContentsMargins(10, 8, 10, 8)
        col.setSpacing(6)
        head = QHBoxLayout()
        head.addWidget(label(caption, "title"))
        meta = label("", "muted")
        head.addWidget(meta, 1)
        col.addLayout(head)
        view = QTableView()
        view.setObjectName("hex")
        view.setModel(model)
        view.setItemDelegateForColumn(COLS, AsciiDelegate(view))
        view.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        view.setShowGrid(False)
        view.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        view.setVerticalScrollMode(QAbstractItemView.ScrollMode.ScrollPerPixel)
        view.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        hh = view.horizontalHeader()
        hh.setSectionResizeMode(QHeaderView.ResizeMode.Fixed)
        vh = view.verticalHeader()
        vh.setSectionResizeMode(QHeaderView.ResizeMode.Fixed)
        view.viewport().installEventFilter(self)
        col.addWidget(view, 1)
        return view, pane, meta

    def eventFilter(self, obj, event) -> bool:  # noqa: N802
        if event.type() == QEvent.Type.Resize and not self._fitting:
            self._fit_columns()
        return super().eventFilter(obj, event)

    def _fit_columns(self) -> None:
        """每行固定 16 字节。按当前半边宽度缩小字号，让十六进制和 ASCII 一整行都落在栏内。"""
        if self._fitting:
            return
        self._fitting = True
        try:
            for view, model in ((self.view_a, self.model_a), (self.view_b, self.model_b)):
                self._fit_one(view, model)
        finally:
            self._fitting = False

    def _fit_one(self, view: QTableView, model: SideModel) -> None:
        avail = view.viewport().width()
        if avail < 80:
            return
        font = fm = None
        hex_w = ascii_w = addr_w = 0
        for px in (13, 12, 11, 10):
            font = QFont(model.font)
            font.setPixelSize(px)
            fm = QFontMetrics(font)
            char_w = max(fm.horizontalAdvance("M"), 1)
            ascii_w = char_w * COLS + 8
            min_hex = fm.horizontalAdvance("FF") + 4
            room = avail - ascii_w
            if room >= min_hex * COLS or px == 10:
                hex_w = max(1, room // COLS)
                addr_w = fm.horizontalAdvance("00000000") + 12
                break
        model.font = font
        hh = view.horizontalHeader()
        for col in range(COLS):
            hh.resizeSection(col, hex_w)
        hh.resizeSection(COLS, ascii_w)
        vh = view.verticalHeader()
        vh.setFixedWidth(addr_w)
        vh.setDefaultSectionSize(fm.height() + 8)
        view.viewport().update()
        hh.viewport().update()
        vh.viewport().update()

    def _bind_scroll(self, src: QTableView, dst: QTableView) -> None:
        def on_value(value: int) -> None:
            if self._syncing:
                return
            self._syncing = True
            dst.verticalScrollBar().setValue(value)
            self._syncing = False

        src.verticalScrollBar().valueChanged.connect(on_value)

    def _apply_theme(self, name: str) -> None:
        self.model_a.set_theme(name)
        self.model_b.set_theme(name)
        if not self._fitting:
            self._fit_columns()

    def _pick(self, edit: QLineEdit, caption: str) -> None:
        path = self.pick_open(f"选择{caption}", edit.text().strip())
        if path:
            edit.setText(path)
            self._run()

    def _run(self) -> None:
        if self.worker is not None:
            return
        pa, pb = self.file_a.text().strip(), self.file_b.text().strip()
        if not (os.path.isfile(pa) and os.path.isfile(pb)):
            set_state(self.verdict, "warn", "请先打开左右两个文件。")
            return

        def job(_task):
            with open(pa, "rb") as f:
                left = f.read()
            with open(pb, "rb") as f:
                right = f.read()
            return left, right, compare.byte_diff_ranges(left, right)

        self.worker = Worker(job, self)
        self.worker.succeeded.connect(self._done)
        self.worker.failed.connect(self._failed)
        self.worker.start()
        self.nav_info.setText("正在对比…")
        self.btn_prev.setEnabled(False)
        self.btn_next.setEnabled(False)

    def _failed(self, exc) -> None:
        self.worker = None
        self._update_nav()
        message(self, "对比失败", describe_error(exc), "error")

    def _done(self, result) -> None:
        self.worker = None
        left, right, ranges = result
        self.ranges = ranges
        total = max(len(left), len(right))
        self.model_a.set_bytes(left, total, ranges)
        self.model_b.set_bytes(right, total, ranges)
        name_a, name_b = os.path.basename(self.file_a.text().strip()), os.path.basename(self.file_b.text().strip())
        self.meta_a.setText(f"{name_a}  ·  {format_bytes(len(left))}")
        self.meta_b.setText(f"{name_b}  ·  {format_bytes(len(right))}")
        diff_bytes = sum(end - start + 1 for start, end in ranges)
        if not ranges:
            set_state(self.verdict, "ok", f"两个文件完全一致（{format_bytes(len(left))}）。")
        elif len(left) != len(right):
            set_state(self.verdict, "warn",
                      f"大小不同：左 {format_bytes(len(left))}，右 {format_bytes(len(right))}。"
                      f"共 {len(ranges)} 处差异、{diff_bytes} 个字节不同。")
        else:
            set_state(self.verdict, "error", f"两个文件不一致：{len(ranges)} 处差异，共 {diff_bytes} 个字节不同。")
        self.ctx.log(f"文件对比完成：{name_a} 与 {name_b}，{diff_bytes} 个字节不同")
        self._update_nav()
        if ranges:
            self._goto(ranges[0][0])

    def _current_offset(self) -> int:
        idx = self.view_a.currentIndex()
        if not idx.isValid():
            return 0
        return idx.row() * COLS + min(idx.column(), COLS - 1)

    def _goto(self, off: int) -> None:
        if self.model_a.total <= 0:
            return
        off = max(0, min(off, self.model_a.total - 1))
        self._syncing = True
        for view in (self.view_a, self.view_b):
            idx = view.model().index(off // COLS, off % COLS)
            view.setCurrentIndex(idx)
            view.scrollTo(idx, QAbstractItemView.ScrollHint.PositionAtCenter)
        self.view_b.verticalScrollBar().setValue(self.view_a.verticalScrollBar().value())
        self._syncing = False
        self._mark_current(off)

    def _mark_current(self, off: int) -> None:
        self.diff_index = next((i for i, (start, end) in enumerate(self.ranges) if start <= off <= end), -1)
        self._update_nav()

    def _step(self, direction: int) -> None:
        if not self.ranges:
            return
        off = self._current_offset()
        if direction > 0:
            target = next((start for start, _end in self.ranges if start > off), self.ranges[0][0])
        else:
            prev = [start for start, _end in self.ranges if start < off]
            target = prev[-1] if prev else self.ranges[-1][0]
        self._goto(target)

    def _update_nav(self) -> None:
        running = self.worker is not None
        ready = bool(self.ranges) and not running
        self.btn_prev.setEnabled(ready)
        self.btn_next.setEnabled(ready)
        if running:
            self.nav_info.setText("正在对比…")
        elif not self.ranges:
            self.nav_info.setText("没有差异" if self.model_a.total else "选择左右两个文件后开始对比。")
        elif self.diff_index >= 0:
            self.nav_info.setText(f"第 {self.diff_index + 1} / {len(self.ranges)} 处差异")
        else:
            self.nav_info.setText(f"共 {len(self.ranges)} 处差异")
