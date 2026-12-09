"""在无显示环境下驱动界面跑一遍主要流程并截图，用于人工检查外观。

    QT_QPA_PLATFORM=offscreen python tools/screenshots.py 输出目录
"""
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from PySide6.QtWidgets import QApplication  # noqa: E402

from unified_host.settings import Settings  # noqa: E402
from unified_host.ui.context import AppContext  # noqa: E402
from unified_host.ui.main_window import MainWindow  # noqa: E402

out = sys.argv[1] if len(sys.argv) > 1 else "shots"
os.makedirs(out, exist_ok=True)
work = tempfile.mkdtemp()
app = QApplication([])
app.setStyle("Fusion")
settings = Settings(os.path.join(work, "settings.json"))
settings.set("save_dir", work)
ctx = AppContext(settings)
win = MainWindow(ctx)
win.show()


def pump(seconds=0.3, until=None):
    end = time.time() + seconds
    while time.time() < end:
        app.processEvents()
        if until and until():
            break
        time.sleep(0.01)
    app.processEvents()


def shot(name):
    pump(0.2)
    win.grab().save(os.path.join(out, name + ".png"))
    print("saved", name)


pump()
shot("01_disconnected")
ctx.connect_to("sim", sys.argv[2] if len(sys.argv) > 2 else "iqr")
pump(10, lambda: ctx.connected and not ctx.busy)
shot("02_burn_connected")
burn = win.pages["burn"]
burn._select(4)
burn._read()
pump(2.0)
shot("03_reading")
pump(60, lambda: not ctx.busy)
shot("04_read_done")
win.show_page("board")
win.pages["board"]._read()
pump(3, lambda: not ctx.busy)
shot("05_board")
ctx.open_in_editor.emit(burn.last_read, 0x40)
pump()
hexp = win.pages["hex"]
hexp.model.setData(hexp.model.index(2, 3), "AB")
hexp.search_mode.setCurrentIndex(1)
hexp.search_edit.setText("FF FF FF FF")
hexp._search()
hexp._goto_offset(0x20)
shot("07_hex")
other = os.path.join(work, "other.bin")
data = bytearray(open(burn.last_read, "rb").read())
data[0x1000:0x1010] = b"\x00" * 16
data[0x700000:0x700100] = b"\x55" * 256
open(other, "wb").write(data)
cmp_page = win.pages["compare"]
win.show_page("compare")
cmp_page.file_a.setText(burn.last_read)
cmp_page.file_b.setText(other)
cmp_page._run()
pump(20, lambda: cmp_page.worker is None)
shot("08_compare")
ctx.set_theme("dark")
win.show_page("burn")
shot("09_burn_dark")
ctx.disconnect_device()
pump()
