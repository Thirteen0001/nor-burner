"""PyInstaller 与双击启动用的入口。"""
import sys

from unified_host.main import main

if __name__ == "__main__":
    sys.exit(main())
