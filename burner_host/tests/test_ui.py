"""界面冒烟测试：在无显示环境下用模拟设备把主要操作点一遍。"""
import os
import time

import pytest

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
pytest.importorskip("PySide6")

from PySide6.QtWidgets import QApplication  # noqa: E402

from unified_host.settings import Settings  # noqa: E402
from unified_host.sim.device import SimChip  # noqa: E402
from unified_host.ui import widgets as ui_widgets  # noqa: E402
from unified_host.ui import page_burn  # noqa: E402
from unified_host.ui.context import AppContext  # noqa: E402
from unified_host.ui.main_window import MainWindow  # noqa: E402


@pytest.fixture(scope="module")
def app():
    app = QApplication.instance() or QApplication([])
    app.setStyle("Fusion")
    return app


def pump(app, seconds=0.2, until=None):
    end = time.time() + seconds
    while time.time() < end:
        app.processEvents()
        if until and until():
            break
        time.sleep(0.005)
    app.processEvents()


@pytest.fixture
def ui(app, tmp_path, monkeypatch):
    settings = Settings(str(tmp_path / "settings.json"))
    settings.set("save_dir", str(tmp_path))
    ctx = AppContext(settings)
    win = MainWindow(ctx)
    win.show()
    asked = []
    monkeypatch.setattr(page_burn, "confirm", lambda *a, **k: asked.append(a[1]) or True)
    monkeypatch.setattr(page_burn, "message", lambda *a, **k: asked.append(a[1]))
    monkeypatch.setattr(ui_widgets, "message", lambda *a, **k: asked.append(a[2]))

    def connect(scenario="iqr"):
        ctx.connect_to("sim", scenario)
        pump(app, 10, lambda: ctx.connected and not ctx.busy)
        assert ctx.connected
        device = ctx.client.transport.device
        if 4 in device.chips and scenario == "iqr":
            device.chips[4] = SimChip("TEST1M", [0xC2, 0x7E], 1024 * 1024, 64 * 1024, seed=5, fill=0.5)
            win.pages["burn"]._rescan()
            pump(app, 10, lambda: not ctx.busy)
        return device

    def idle(seconds=30):
        pump(app, 0.05)
        pump(app, seconds, lambda: not ctx.busy)
        assert not ctx.busy

    yield win, ctx, connect, idle, asked
    ctx.disconnect_device()
    pump(app, 0.2)
    win.close()


def test_read_then_write_without_erase(ui, app, tmp_path):
    win, ctx, connect, idle, asked = ui
    device = connect()
    burn = win.pages["burn"]
    burn._select(4)
    original = bytes(device.chips[4].mem)

    burn._read()
    idle()
    assert open(burn.last_read, "rb").read() == original
    assert "100.0%" in burn.progress.percent.text()

    # 不勾“写入前擦除”：只把位从 1 改成 0 的文件可以直接写进去
    image = bytearray(original)
    image[0x10] &= 0x0F
    path = tmp_path / "new.bin"
    path.write_bytes(image)
    burn.input.setText(str(path))
    burn.chk_erase.setChecked(False)
    assert burn.btn_write.isEnabled()
    burn._write()
    idle()
    assert bytes(device.chips[4].mem) == bytes(image)
    assert "确认写入" in asked


def test_write_without_erase_refuses_incompatible_file(ui, app, tmp_path):
    win, ctx, connect, idle, asked = ui
    device = connect()
    burn = win.pages["burn"]
    burn._select(4)
    before = bytes(device.chips[4].mem)
    path = tmp_path / "ff.bin"
    path.write_bytes(b"\xFF" * len(before))
    burn.input.setText(str(path))
    burn.chk_erase.setChecked(False)
    burn._write()
    idle()
    assert bytes(device.chips[4].mem) == before
    assert any("擦除" in str(text) for text in asked[1:])


def test_oversized_file_is_rejected_before_any_command(ui, app, tmp_path):
    win, ctx, connect, idle, asked = ui
    device = connect()
    burn = win.pages["burn"]
    burn._select(4)
    before = bytes(device.chips[4].mem)
    path = tmp_path / "big.bin"
    path.write_bytes(b"\x00" * (len(before) + 2))
    burn.input.setText(str(path))
    burn._write()
    idle()
    assert "无法写入" in asked and "确认写入" not in asked
    assert bytes(device.chips[4].mem) == before


def test_connecting_and_browsing_never_writes_board_id(ui, app):
    win, ctx, connect, idle, asked = ui
    device = connect("blank")
    for key in win.pages:
        win.show_page(key)
        idle()
    win.pages["board"]._read()
    idle()
    assert device.eeprom_writes == 0 and device.eeid_text_commands == 0


def test_text_firmware_shows_board_without_flash_commands(ui, app):
    win, ctx, connect, idle, asked = ui
    device = connect("legacy")
    assert "pins" not in win.pages
    assert ctx.board is not None and ctx.board.valid and ctx.board.board_id == 0x0003
    assert any(c.ready and c.name == "MX29GL128" for c in ctx.chips)
    burn = win.pages["burn"]
    assert burn.scroll.isVisible()
    assert not burn.btn_read.isEnabled() and not burn.btn_write.isEnabled() and not burn.btn_erase.isEnabled()
    assert "旧" not in win.device_text.text() and "引脚" not in burn.notice.text()
    win.show_page("board")
    idle()
    assert win.pages["board"].fields["id"].text() == "0003"
    assert not win.pages["board"].btn_read.isEnabled()
    assert device.eeid_text_commands == 0


def test_compare_view_marks_bytes_and_jumps(ui, app, tmp_path):
    from PySide6.QtCore import Qt

    from unified_host.ui.page_compare import ASCII_ROLE, COLS

    win, ctx, connect, idle, asked = ui
    left = tmp_path / "a.bin"
    right = tmp_path / "b.bin"
    left.write_bytes(b"ABCDEFGH" + b"\x00" * 8)
    right.write_bytes(b"ABCXEFGH" + b"\x11" * 8)
    page = win.pages["compare"]
    win.show_page("compare")
    page.file_a.setText(str(left))
    page.file_b.setText(str(right))
    page._run()
    pump(app, 5, lambda: page.worker is None and page.ranges)
    assert page.ranges == [(3, 3), (8, 15)]
    assert page.model_a.data(page.model_a.index(0, 3), Qt.ItemDataRole.BackgroundRole) == page.model_a.colors["diff"]
    assert page.model_a.data(page.model_a.index(0, 0), Qt.ItemDataRole.BackgroundRole) is None
    assert page.model_a.data(page.model_a.index(0, 3)) == "44"
    assert page.model_b.data(page.model_b.index(0, 3)) == "58"
    left_ascii = page.model_a.data(page.model_a.index(0, COLS), ASCII_ROLE)
    right_ascii = page.model_b.data(page.model_b.index(0, COLS), ASCII_ROLE)
    assert left_ascii[3] == ("D", True) and right_ascii[3] == ("X", True)
    assert left_ascii[0] == ("A", False)
    assert page._current_offset() == 3
    page._step(1)
    assert page._current_offset() == 8 and page.diff_index == 1
    page._step(-1)
    assert page._current_offset() == 3 and page.diff_index == 0


def test_hex_ascii_edit_writes_the_whole_row(app):
    from unified_host.ui.page_hex import COLS, HexModel

    model = HexModel()
    model.load(b"BOOT\xff" + b"\x00" * 11)
    assert model.data(model.index(0, COLS)) == "BOOT." + "." * 11
    assert model.setData(model.index(0, COLS), "Z47212325C" + "." * 6)
    assert bytes(model.buf[:10]) == b"Z47212325C"
    assert model.buf[10:] == b"\x00" * 6
    fresh = HexModel()
    fresh.load(b"BOOT\xff")
    assert fresh.setData(fresh.index(0, COLS), "BOAT.")
    assert bytes(fresh.buf) == b"BOAT\xff"


def test_board_specific_page_follows_the_connected_board(ui, app):
    """docs/extending.md 里的做法：板型专用页面随连接的扩展板出现和消失。"""
    from unified_host import boards
    from unified_host.ui.page import Page
    from unified_host.ui.widgets import button, card, label

    class ExtraPage(Page):
        title = "我的功能"

        def build(self):
            box, lay = card("操作")
            self.result = label("", "muted")
            self.btn = button("读取前 16 字节", self._run, "primary")
            lay.addWidget(self.btn)
            lay.addWidget(self.result)
            self.body.addWidget(box)

        def _run(self):
            client = self.client
            self.ctx.run_task("读取", lambda task: client.read(1, 0, 16),
                              on_done=lambda data: self.result.setText(data.hex(" ").upper()))

    win, ctx, connect, idle, asked = ui
    profile = boards.lookup(0x0003)
    profile.extra_pages.append(("我的功能", ExtraPage))
    try:
        device = connect()
        key = next(k for k in win.pages if k.startswith("board0003"))
        win.show_page(key)
        win.pages[key]._run()
        idle()
        assert win.pages[key].result.text() == bytes(device.chips[1].mem[:16]).hex(" ").upper()
        ctx.disconnect_device()
        pump(app, 0.3)
        assert not any(k.startswith("board0003") for k in win.pages)
    finally:
        profile.extra_pages.clear()
