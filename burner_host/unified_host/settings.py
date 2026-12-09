"""用户设置：一个 JSON 文件，损坏或缺失时用默认值。"""
from __future__ import annotations

import json
import os
import sys

DEFAULTS = {
    "theme": "light",
    "save_dir": "",
    "last_dir": "",
    "erase_before_write": True,
    "verify_after_write": True,
    "byte_compare": False,
    "backup_before_write": False,
    "save_read_record": True,
    "show_other_ports": False,
    "bookmarks": [],
}


def settings_path() -> str:
    base = os.environ.get("APPDATA") if sys.platform == "win32" else os.environ.get("XDG_CONFIG_HOME")
    if not base:
        base = os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "BurnerHost", "settings.json")


class Settings:
    def __init__(self, path: str | None = None) -> None:
        self.path = path or settings_path()
        self.data = dict(DEFAULTS)
        try:
            with open(self.path, encoding="utf-8") as f:
                loaded = json.load(f)
            if isinstance(loaded, dict):
                self.data.update(loaded)
        except (OSError, ValueError):
            pass

    def get(self, key: str):
        return self.data.get(key, DEFAULTS.get(key))

    def set(self, key: str, value) -> None:
        if self.data.get(key) == value:
            return
        self.data[key] = value
        try:
            os.makedirs(os.path.dirname(self.path), exist_ok=True)
            with open(self.path, "w", encoding="utf-8") as f:
                json.dump(self.data, f, ensure_ascii=False, indent=2)
        except OSError:
            pass
