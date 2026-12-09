"""二进制编辑页：十六进制查看与修改、跳转、书签、搜索、数据解析。"""
from __future__ import annotations

import bisect
import os
import re
import struct

from PySide6.QtCore import QAbstractTableModel, QEvent, QModelIndex, Qt
from PySide6.QtGui import QColor, QFont, QFontMetrics, QKeySequence, QPainter, QShortcut
from PySide6.QtWidgets import (QAbstractItemView, QComboBox, QGridLayout, QHBoxLayout, QHeaderView, QInputDialog,
                               QLineEdit, QStyle, QStyledItemDelegate, QTableView, QVBoxLayout)

from .. import protocol as P
from ..progress import format_bytes
from . import theme
from .page import Page
from .widgets import banner, button, card, confirm, label, message, set_state

COLS = 16
MAX_MATCHES = 20000


def _ascii_text(chunk: bytes) -> str:
    return "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)


class AsciiDelegate(QStyledItemDelegate):
    """双击 ASCII 列，把这一整行当成一段文本来改。"""

    _PAD = 6

    def __init__(self, view) -> None:
        super().__init__(view)
        self._cursor = 0
        view.viewport().installEventFilter(self)

    def eventFilter(self, obj, event) -> bool:  # noqa: N802
        if event.type() == QEvent.Type.MouseButtonDblClick:
            view = self.parent()
            pos = event.position().toPoint() if hasattr(event, "position") else event.pos()
            index = view.indexAt(pos)
            if index.isValid() and index.column() == COLS:
                self._cursor = self._char_at(view.visualRect(index), pos, index)
        return False

    @staticmethod
    def _char_width(font) -> int:
        return max(QFontMetrics(font).horizontalAdvance("M"), 8)

    def _char_at(self, rect, pos, index) -> int:
        text = index.data(Qt.ItemDataRole.DisplayRole) or ""
        if not text:
            return 0
        font = index.data(Qt.ItemDataRole.FontRole)
        x = pos.x() - rect.x() - self._PAD
        return min(len(text), max(0, x // self._char_width(font)))

    def paint(self, painter: QPainter, option, index) -> None:  # noqa: N802
        painter.save()
        font = index.data(Qt.ItemDataRole.FontRole) or option.font
        painter.setFont(font)
        selected = bool(option.state & QStyle.StateFlag.State_Selected)
        painter.fillRect(option.rect, option.palette.highlight() if selected else option.palette.base())
        text = index.data(Qt.ItemDataRole.DisplayRole) or ""
        model = index.model()
        char_w = self._char_width(font)
        base = index.row() * COLS
        x = option.rect.x() + self._PAD
        for i, char in enumerate(text):
            off = base + i
            if not selected and off in getattr(model, "modified", ()):
                painter.fillRect(x, option.rect.y() + 2, char_w, option.rect.height() - 4, model.colors["modified"])
            elif not selected and model.match_starts and model._in_match(off):
                painter.fillRect(x, option.rect.y() + 2, char_w, option.rect.height() - 4, model.colors["match"])
            painter.setPen(option.palette.highlightedText().color() if selected else model.colors["text"])
            painter.drawText(x, option.rect.y(), char_w, option.rect.height(), int(Qt.AlignmentFlag.AlignCenter), char)
            x += char_w
        painter.restore()

    def createEditor(self, parent, option, index):  # noqa: N802
        edit = QLineEdit(parent)
        edit.setAlignment(Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter)
        font = index.data(Qt.ItemDataRole.FontRole)
        if font:
            edit.setFont(font)
        return edit

    def setEditorData(self, editor, index) -> None:  # noqa: N802
        text = index.data(Qt.ItemDataRole.EditRole) or ""
        editor.setText(text)
        editor.setCursorPosition(min(self._cursor, len(text)))

    def setModelData(self, editor, model, index) -> None:  # noqa: N802
        model.setData(index, editor.text())

    def updateEditorGeometry(self, editor, option, index) -> None:  # noqa: N802
        editor.setGeometry(option.rect)


def parse_offset(text: str) -> int:
    text = text.strip().replace("_", "")
    if text.lower().endswith("h"):
        return int(text[:-1], 16)
    return int(text, 0) if text.lower().startswith("0x") else int(text, 16)


class HexModel(QAbstractTableModel):
    def __init__(self) -> None:
        super().__init__()
        self.buf = bytearray()
        self.modified: set = set()
        self.match_starts: list = []
        self.match_len = 0
        self.colors = {}
        self.font = QFont()
        self.set_theme("light")

    def set_theme(self, name: str) -> None:
        self.colors = {k: QColor(theme.color(name, k)) for k in ("modified", "match", "muted", "text")}
        self.font = QFont("Cascadia Mono")
        self.font.setStyleHint(QFont.StyleHint.Monospace)
        self.font.setFamilies(["Cascadia Mono", "Consolas", "DejaVu Sans Mono", "WenQuanYi Micro Hei Mono"])
        self.layoutChanged.emit()

    def load(self, data: bytes) -> None:
        self.beginResetModel()
        self.buf = bytearray(data)
        self.modified = set()
        self.match_starts = []
        self.endResetModel()

    def rowCount(self, parent=QModelIndex()) -> int:  # noqa: N802
        return 0 if parent.isValid() else (len(self.buf) + COLS - 1) // COLS

    def columnCount(self, parent=QModelIndex()) -> int:  # noqa: N802
        return 0 if parent.isValid() else COLS + 1

    def offset(self, index: QModelIndex) -> int:
        return index.row() * COLS + min(index.column(), COLS - 1)

    def _in_match(self, off: int) -> bool:
        i = bisect.bisect_right(self.match_starts, off) - 1
        return i >= 0 and off < self.match_starts[i] + self.match_len

    def data(self, index: QModelIndex, role=Qt.ItemDataRole.DisplayRole):
        row, col = index.row(), index.column()
        base = row * COLS
        if col == COLS:
            if role in (Qt.ItemDataRole.DisplayRole, Qt.ItemDataRole.EditRole):
                return _ascii_text(self.buf[base:base + COLS])
            if role == Qt.ItemDataRole.FontRole:
                return self.font
            if role == Qt.ItemDataRole.BackgroundRole:
                chunk = range(base, min(base + COLS, len(self.buf)))
                if any(off in self.modified for off in chunk):
                    return self.colors["modified"]
                if self.match_starts and any(self._in_match(off) for off in chunk):
                    return self.colors["match"]
            return None
        off = base + col
        if off >= len(self.buf):
            return None
        if role in (Qt.ItemDataRole.DisplayRole, Qt.ItemDataRole.EditRole):
            return f"{self.buf[off]:02X}"
        if role == Qt.ItemDataRole.TextAlignmentRole:
            return int(Qt.AlignmentFlag.AlignCenter)
        if role == Qt.ItemDataRole.FontRole:
            return self.font
        if role == Qt.ItemDataRole.BackgroundRole:
            if off in self.modified:
                return self.colors["modified"]
            if self.match_starts and self._in_match(off):
                return self.colors["match"]
        if role == Qt.ItemDataRole.ForegroundRole:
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

    def flags(self, index: QModelIndex):
        base = Qt.ItemFlag.ItemIsEnabled | Qt.ItemFlag.ItemIsSelectable
        row_base = index.row() * COLS
        if row_base < len(self.buf) and (index.column() == COLS or self.offset(index) < len(self.buf)):
            base |= Qt.ItemFlag.ItemIsEditable
        return base

    def setData(self, index: QModelIndex, value, role=Qt.ItemDataRole.EditRole) -> bool:  # noqa: N802
        if role != Qt.ItemDataRole.EditRole:
            return False
        if index.column() == COLS:
            return self._set_ascii(index.row(), str(value))
        try:
            byte = int(str(value).strip(), 16)
        except ValueError:
            return False
        off = self.offset(index)
        if not 0 <= byte <= 0xFF or off >= len(self.buf):
            return False
        self._write_byte(off, byte)
        self.dataChanged.emit(self.index(index.row(), 0), self.index(index.row(), COLS))
        return True

    def _write_byte(self, off: int, byte: int) -> None:
        if self.buf[off] != byte:
            self.buf[off] = byte
            self.modified.add(off)

    def _set_ascii(self, row: int, text: str) -> bool:
        base = row * COLS
        if base >= len(self.buf):
            return False
        count = min(COLS, len(self.buf) - base)
        old = _ascii_text(self.buf[base:base + count])
        new = text.replace("\n", "").replace("\r", "")[:count]
        for i, (prev, char) in enumerate(zip(old, new)):
            if prev == char or not (32 <= ord(char) < 127):
                continue
            self._write_byte(base + i, ord(char))
        self.dataChanged.emit(self.index(row, 0), self.index(row, COLS))
        return True

    def set_matches(self, starts: list, length: int) -> None:
        self.match_starts, self.match_len = starts, length
        if self.rowCount():
            self.dataChanged.emit(self.index(0, 0), self.index(self.rowCount() - 1, COLS - 1),
                                  [Qt.ItemDataRole.BackgroundRole])


class HexPage(Page):
    title = "二进制编辑"
    subtitle = "查看和修改 bin 文件。十六进制和 ASCII 都可以改，改过的字节会标出，保存前不会写回磁盘。"
    scrollable = False

    def build(self) -> None:
        self.path = ""
        self.match_index = -1

        box, lay = card()
        row = QHBoxLayout()
        row.addWidget(label("当前文件", "muted"))
        self.file_edit = QLineEdit()
        self.file_edit.setReadOnly(True)
        self.file_edit.setPlaceholderText("打开一个 bin 文件，或在烧录页读取后点「在编辑器中打开」")
        row.addWidget(self.file_edit, 1)
        row.addWidget(button("打开…", self._open, "primary"))
        self.btn_save = button("保存", self._save)
        self.btn_save_as = button("另存为…", self._save_as)
        self.btn_send = button("设为写入文件", self._send, tip="把当前文件送到烧录页的「输入文件」。")
        for b in (self.btn_save, self.btn_save_as, self.btn_send):
            row.addWidget(b)
        lay.addLayout(row)

        row = QHBoxLayout()
        row.addWidget(label("跳转", "muted"))
        self.goto_edit = QLineEdit("0x00000000")
        self.goto_edit.setMaximumWidth(120)
        self.goto_edit.returnPressed.connect(self._goto)
        row.addWidget(self.goto_edit)
        row.addWidget(button("跳转", self._goto, "small"))
        self.btn_prev = button("上一段数据", lambda: self._jump_data(-1), "small", "跳到上一段非 FF 数据的开头")
        self.btn_next = button("下一段数据", lambda: self._jump_data(1), "small", "跳到下一段非 FF 数据的开头")
        row.addWidget(self.btn_prev)
        row.addWidget(self.btn_next)
        row.addSpacing(10)
        row.addWidget(label("书签", "muted"))
        self.bookmarks = QComboBox()
        self.bookmarks.setMinimumWidth(180)
        self.bookmarks.activated.connect(self._apply_bookmark)
        row.addWidget(self.bookmarks)
        row.addWidget(button("保存地址", self._add_bookmark, "small"))
        row.addWidget(button("删除", self._del_bookmark, "small"))
        row.addStretch(1)
        lay.addLayout(row)

        row = QHBoxLayout()
        row.addWidget(label("搜索", "muted"))
        self.search_mode = QComboBox()
        self.search_mode.addItems(["ASCII 文本", "十六进制"])
        row.addWidget(self.search_mode)
        self.search_edit = QLineEdit()
        self.search_edit.setPlaceholderText("例如 BOOT，或 55 AA 00 FF")
        self.search_edit.returnPressed.connect(self._search)
        row.addWidget(self.search_edit, 1)
        row.addWidget(button("查找", self._search, "small"))
        self.btn_find_prev = button("上一个", lambda: self._step_match(-1), "small")
        self.btn_find_next = button("下一个", lambda: self._step_match(1), "small")
        row.addWidget(self.btn_find_prev)
        row.addWidget(self.btn_find_next)
        row.addWidget(button("清除", self._clear_search, "small"))
        self.search_info = label("", "muted")
        self.search_info.setMinimumWidth(120)
        row.addWidget(self.search_info)
        lay.addLayout(row)
        self.body.addWidget(box)

        self.notice = banner()
        self.body.addWidget(self.notice)

        main = QHBoxLayout()
        main.setSpacing(12)
        self.model = HexModel()
        self.view = QTableView()
        self.view.setObjectName("hex")
        self.view.setModel(self.model)
        self.view.setItemDelegateForColumn(COLS, AsciiDelegate(self.view))
        self.view.setShowGrid(False)
        self.view.setSelectionMode(QAbstractItemView.SelectionMode.ContiguousSelection)
        self.view.setVerticalScrollMode(QAbstractItemView.ScrollMode.ScrollPerItem)
        hh = self.view.horizontalHeader()
        hh.setSectionResizeMode(QHeaderView.ResizeMode.Fixed)
        hh.setDefaultSectionSize(30)
        hh.setMinimumSectionSize(20)
        hh.setSectionResizeMode(COLS, QHeaderView.ResizeMode.Stretch)
        vh = self.view.verticalHeader()
        vh.setSectionResizeMode(QHeaderView.ResizeMode.Fixed)
        vh.setDefaultSectionSize(24)
        vh.setMinimumWidth(86)
        self.view.setToolTip("双击一行 ASCII，编辑这一整行文字，回车后写回。"
                             "点号表示不可打印字节，不改动的点号会保持原字节。单个字节请直接改左边的十六进制。")
        self.view.selectionModel().currentChanged.connect(lambda cur, _prev: self._inspect(cur))
        self.model.dataChanged.connect(lambda *_: self._update_status())
        main.addWidget(self.view, 1)

        side, lay = card("数据解析")
        side.setFixedWidth(280)
        grid = QGridLayout()
        grid.setVerticalSpacing(6)
        self.inspect = {}
        for r, (key, caption) in enumerate((("off", "偏移"), ("u8", "无符号 8 位"), ("i8", "有符号 8 位"),
                                            ("bin", "二进制"), ("u16le", "16 位 小端"), ("u16be", "16 位 大端"),
                                            ("u32le", "32 位 小端"), ("u32be", "32 位 大端"), ("txt", "文本"))):
            grid.addWidget(label(caption, "caption"), r, 0)
            v = label("--", "mono", selectable=True)
            self.inspect[key] = v
            grid.addWidget(v, r, 1)
        grid.setColumnStretch(1, 1)
        lay.addLayout(grid)
        lay.addStretch(1)
        self.file_stats = label("", "muted", wrap=True, selectable=True)
        lay.addWidget(self.file_stats)
        main.addWidget(side)
        self.body.addLayout(main, 1)

        self.status = label("未打开文件", "muted")
        self.body.addWidget(self.status)

        QShortcut(QKeySequence.StandardKey.Save, self, self._save)
        QShortcut(QKeySequence.StandardKey.Find, self, self.search_edit.setFocus)
        QShortcut(QKeySequence(Qt.Key.Key_F3), self, lambda: self._step_match(1))
        QShortcut(QKeySequence("Shift+F3"), self, lambda: self._step_match(-1))
        self.ctx.open_in_editor.connect(self.open_path)
        self.ctx.theme_changed.connect(self.model.set_theme)
        self.model.set_theme(self.ctx.settings.get("theme"))
        self._load_bookmarks()
        self._update_status()

    # ------------------------------------------------------------ 文件

    @property
    def dirty(self) -> bool:
        return bool(self.model.modified)

    def confirm_discard(self) -> bool:
        if not self.dirty:
            return True
        return confirm(self, "放弃未保存的修改？",
                       f"当前文件有 {len(self.model.modified)} 个字节被修改但还没有保存。", ok_text="放弃修改",
                       danger=True)

    def _open(self) -> None:
        path = self.pick_open("打开二进制文件", self.path)
        if path:
            self.open_path(path, 0)

    def open_path(self, path: str, offset: int = 0) -> None:
        self.ctx.navigate.emit("hex")
        if path != self.path or self.dirty:
            if not self.confirm_discard():
                return
            try:
                with open(path, "rb") as f:
                    data = f.read()
            except OSError as exc:
                message(self, "无法打开文件", str(exc), "error")
                return
            self.path = path
            self.file_edit.setText(path)
            self.model.load(data)
            self._clear_search()
            self.file_stats.setText(f"大小 {format_bytes(len(data))}\n{len(data)} 字节\nCRC32 0x{P.crc32(data):08X}\n"
                                    f"非 FF {format_bytes(len(data) - data.count(0xFF))}")
            self.ctx.log(f"编辑器已打开 {path}（{format_bytes(len(data))}）")
        self._update_status()
        self._goto_offset(offset)

    def _write(self, path: str) -> bool:
        try:
            tmp = path + ".tmp"
            with open(tmp, "wb") as f:
                f.write(self.model.buf)
            os.replace(tmp, path)
        except OSError as exc:
            message(self, "保存失败", str(exc), "error")
            return False
        count = len(self.model.modified)
        self.model.modified = set()
        self.model.layoutChanged.emit()
        self.path = path
        self.file_edit.setText(path)
        data = bytes(self.model.buf)
        self.file_stats.setText(f"大小 {format_bytes(len(data))}\n{len(data)} 字节\nCRC32 0x{P.crc32(data):08X}\n"
                                f"非 FF {format_bytes(len(data) - data.count(0xFF))}")
        self.ctx.log(f"已保存 {path}（修改 {count} 个字节，CRC32 0x{P.crc32(data):08X}）")
        self._update_status()
        return True

    def _save(self) -> None:
        if not self.path or not self.dirty:
            return
        if confirm(self, "覆盖保存", f"将把 {len(self.model.modified)} 个字节的修改写回原文件：\n{self.path}",
                   ok_text="保存"):
            self._write(self.path)

    def _save_as(self) -> None:
        if not self.path:
            return
        root, ext = os.path.splitext(self.path)
        path = self.pick_save("另存为", root + "_edited" + (ext or ".bin"))
        if path:
            self._write(path)

    def _send(self) -> None:
        if self.dirty:
            message(self, "请先保存", "当前文件有未保存的修改。烧录页写入的是磁盘上的文件，请先保存或另存为。", "warn")
            return
        self.ctx.use_as_input.emit(self.path)
        self.ctx.navigate.emit("burn")

    # ------------------------------------------------------------ 导航

    def _current(self) -> int:
        idx = self.view.currentIndex()
        return self.model.offset(idx) if idx.isValid() else 0

    def _goto_offset(self, off: int) -> None:
        if not self.model.buf:
            return
        off = max(0, min(off, len(self.model.buf) - 1))
        idx = self.model.index(off // COLS, off % COLS)
        self.view.setCurrentIndex(idx)
        self.view.scrollTo(idx, QAbstractItemView.ScrollHint.PositionAtCenter)
        self.goto_edit.setText(f"0x{off:08X}")

    def _goto(self) -> None:
        try:
            off = parse_offset(self.goto_edit.text())
        except ValueError:
            set_state(self.notice, "warn", "偏移格式不对。可以输入 0x1F000、1F000 或 1F000h。")
            return
        if off >= len(self.model.buf):
            set_state(self.notice, "warn", f"偏移 0x{off:X} 超出文件大小 0x{len(self.model.buf):X}。")
            return
        set_state(self.notice, "", "")
        self._goto_offset(off)

    def _jump_data(self, direction: int) -> None:
        """跳到相邻一段非 FF 数据的开头（按行判断，连续的空白行算间隔）。"""
        buf = self.model.buf
        if not buf:
            return
        blank = b"\xFF" * COLS
        row = self._current() // COLS

        def is_blank(r: int) -> bool:
            return bytes(buf[r * COLS:(r + 1) * COLS]).ljust(COLS, b"\xFF") == blank

        if direction > 0:
            pos = (row + 1) * COLS
            if not is_blank(row):  # 先走出当前这段数据
                gap = buf.find(blank, pos - pos % COLS)
                while gap >= 0 and gap % COLS:
                    gap = buf.find(blank, gap + COLS - gap % COLS)
                if gap < 0:
                    return
                pos = gap
            m = re.compile(rb"[^\xff]").search(buf, pos)
            if m:
                self._goto_offset(m.start() - m.start() % COLS)
        else:
            r = row - 1
            while r >= 0 and not is_blank(r):   # 当前段内向上
                r -= 1
            if r < 0 and row > 0 and not is_blank(0):
                self._goto_offset(0)
                return
            while r >= 0 and is_blank(r):       # 越过空白
                r -= 1
            if r < 0:
                return
            while r > 0 and not is_blank(r - 1):  # 到上一段的开头
                r -= 1
            self._goto_offset(r * COLS)

    # ------------------------------------------------------------ 书签

    def _load_bookmarks(self) -> None:
        self.bookmarks.clear()
        self.bookmarks.addItem("选择书签…", None)
        for b in self.ctx.settings.get("bookmarks") or []:
            self.bookmarks.addItem(f"{b['name']}  0x{b['offset']:08X}", b["offset"])

    def _apply_bookmark(self, index: int) -> None:
        off = self.bookmarks.itemData(index)
        if off is not None:
            self._goto_offset(off)

    def _add_bookmark(self) -> None:
        off = self._current()
        name, ok = QInputDialog.getText(self, "保存地址", f"给地址 0x{off:08X} 起个名字：")
        if ok and name.strip():
            items = [b for b in (self.ctx.settings.get("bookmarks") or []) if b["offset"] != off]
            items.append({"name": name.strip(), "offset": off})
            self.ctx.settings.set("bookmarks", sorted(items, key=lambda b: b["offset"]))
            self._load_bookmarks()

    def _del_bookmark(self) -> None:
        off = self.bookmarks.currentData()
        if off is None:
            return
        self.ctx.settings.set("bookmarks", [b for b in self.ctx.settings.get("bookmarks") if b["offset"] != off])
        self._load_bookmarks()

    # ------------------------------------------------------------ 搜索

    def _search(self) -> None:
        text = self.search_edit.text()
        if not text or not self.model.buf:
            return
        if self.search_mode.currentIndex() == 0:
            pattern = text.encode("utf-8")
        else:
            try:
                pattern = bytes.fromhex(re.sub(r"0x|[\s,]", "", text, flags=re.I))
            except ValueError:
                set_state(self.notice, "warn", "十六进制格式不对。例如：55 AA 00 FF")
                return
        if not pattern:
            return
        set_state(self.notice, "", "")
        starts = []
        pos = self.model.buf.find(pattern)
        while pos >= 0 and len(starts) < MAX_MATCHES:
            starts.append(pos)
            pos = self.model.buf.find(pattern, pos + len(pattern))
        self.model.set_matches(starts, len(pattern))
        if not starts:
            self.match_index = -1
            self.search_info.setText("没有找到")
            return
        self.match_index = bisect.bisect_left(starts, self._current()) % len(starts)
        self._show_match()

    def _step_match(self, step: int) -> None:
        starts = self.model.match_starts
        if starts:
            self.match_index = (self.match_index + step) % len(starts)
            self._show_match()

    def _show_match(self) -> None:
        starts = self.model.match_starts
        more = "+" if len(starts) >= MAX_MATCHES else ""
        self.search_info.setText(f"第 {self.match_index + 1} / {len(starts)}{more} 处")
        self._goto_offset(starts[self.match_index])

    def _clear_search(self) -> None:
        self.model.set_matches([], 0)
        self.match_index = -1
        self.search_info.setText("")

    # ------------------------------------------------------------ 状态

    def _inspect(self, index: QModelIndex) -> None:
        buf = self.model.buf
        if not index.isValid() or not buf:
            for v in self.inspect.values():
                v.setText("--")
            return
        off = self.model.offset(index)
        chunk = bytes(buf[off:off + 4])
        self.goto_edit.setText(f"0x{off:08X}")
        self.inspect["off"].setText(f"0x{off:08X}  ({off})")
        self.inspect["u8"].setText(str(chunk[0]))
        self.inspect["i8"].setText(str(struct.unpack("b", chunk[:1])[0]))
        self.inspect["bin"].setText(f"{chunk[0]:08b}")
        for key, fmt, n in (("u16le", "<H", 2), ("u16be", ">H", 2), ("u32le", "<I", 4), ("u32be", ">I", 4)):
            if len(chunk) >= n:
                value = struct.unpack(fmt, chunk[:n])[0]
                self.inspect[key].setText(f"{value}  (0x{value:0{n * 2}X})")
            else:
                self.inspect[key].setText("--")
        self.inspect["txt"].setText("".join(chr(b) if 32 <= b < 127 else "." for b in buf[off:off + 16]))
        self._update_status()

    def _update_status(self) -> None:
        has = bool(self.path)
        for b in (self.btn_save_as, self.btn_send, self.btn_prev, self.btn_next, self.btn_find_prev,
                  self.btn_find_next):
            b.setEnabled(has)
        self.btn_save.setEnabled(has and self.dirty)
        if not has:
            self.status.setText("未打开文件")
            return
        text = f"{os.path.basename(self.path)} · {format_bytes(len(self.model.buf))} · 光标 0x{self._current():08X}"
        if self.dirty:
            text += f" · 已修改 {len(self.model.modified)} 个字节（未保存）"
        self.status.setText(text)
