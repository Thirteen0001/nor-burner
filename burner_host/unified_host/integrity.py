"""读出文件的完整性检查（移植自旧版 NorFlashReader 的 DumpIntegrity）。

地址线没接好或没驱动时，读出的文件长度正确但内容是低地址区域的重复。
"""
from __future__ import annotations

import os

TILE = 128 * 1024
GROUP = 8


def describe_alias_problem(path: str) -> str | None:
    size = os.path.getsize(path)
    if size < TILE * GROUP or size % TILE:
        return None
    blank = b"\xFF" * TILE
    checked = aliased = 0
    with open(path, "rb") as f:
        while f.tell() + TILE * GROUP <= size:
            tiles = [f.read(TILE) for _ in range(GROUP)]
            # 空白窗口里 8 块全是 FF，看起来像镜像，必须忽略
            if tiles[0] == blank:
                continue
            checked += 1
            if all(t == tiles[0] for t in tiles[1:]):
                aliased += 1
    if not checked or not aliased:
        return None
    if aliased == checked:
        return ("检测到典型的地址镜像：每个非空白 1MB 窗口内的 8 个 128KB 块完全相同。"
                "读出的不是完整 Flash 内容，请检查 A16/A17/A18 地址线的驱动。")
    return (f"检测到部分地址镜像：{aliased}/{checked} 个非空白 1MB 窗口内 128KB 块重复。"
            "读出可能不完整，请检查高位地址线。")
