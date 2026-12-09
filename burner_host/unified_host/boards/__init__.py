"""板型注册表。

新增扩展板：在本目录加一个模块，定义 PROFILE，然后在本文件末尾 import 并加进 _PROFILES。
（用普通的 import 而不是按名字动态加载，PyInstaller 才能把模块打进 exe。）
"""
from __future__ import annotations

from .common import BoardProfile

REGISTRY: dict = {}


def register(profile: BoardProfile) -> None:
    REGISTRY[profile.board_id] = profile


def lookup(board_id: int) -> BoardProfile:
    """未登记的板型返回通用描述，上位机仍可用通用烧录页和诊断页。"""
    profile = REGISTRY.get(board_id)
    if profile is None:
        profile = BoardProfile(board_id, f"未登记的扩展板 {board_id:04X}",
                               "本软件还不认识这个板型 ID，按通用方式处理。")
    return profile


def all_profiles() -> list:
    return [REGISTRY[k] for k in sorted(REGISTRY)]


from . import fx5u, iqr_q, tsop48_56  # noqa: E402

_PROFILES = [tsop48_56.PROFILE, fx5u.PROFILE, iqr_q.PROFILE]

for _profile in _PROFILES:
    register(_profile)
