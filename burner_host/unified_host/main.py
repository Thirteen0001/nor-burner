"""统一烧录器上位机的唯一入口。

    python -m unified_host            正常启动
    python -m unified_host --sim iqr  启动后直接连接模拟设备（演示用）
"""
from __future__ import annotations

import argparse
import sys


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="统一烧录器上位机")
    parser.add_argument("--sim", metavar="场景", help="启动后连接模拟设备：iqr / tsop / spi / spi3 / blank / legacy")
    parser.add_argument("--theme", choices=["light", "dark"], help="界面主题")
    args = parser.parse_args(argv)

    from PySide6.QtWidgets import QApplication

    from . import APP_NAME
    from .ui.context import AppContext
    from .ui.main_window import MainWindow

    app = QApplication(sys.argv[:1])
    app.setApplicationName(APP_NAME)
    app.setStyle("Fusion")
    ctx = AppContext()
    if args.theme:
        ctx.settings.set("theme", args.theme)
    window = MainWindow(ctx)
    window.show()
    if args.sim:
        ctx.connect_to("sim", args.sim)
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
