"""扩展板 EEPROM（24C02 @0x50）里的 16 字节板型描述符。

格式与固件 usb_cmd.c 中的 s_eeid_tsop / s_eeid_iqr 一致：
"BRD1" + 板型(2, 大端) + 版本(1) + 0×7 + CRC-16/CCITT-FALSE(前 14 字节, 大端)。
"""
from __future__ import annotations

from dataclasses import dataclass

from .protocol import crc16

MAGIC = b"BRD1"
DESC_SIZE = 16


@dataclass
class Descriptor:
    board_id: int
    version: int
    valid: bool
    blank: bool
    reason: str = ""


def build(board_id: int, version: int = 1) -> bytes:
    body = MAGIC + board_id.to_bytes(2, "big") + bytes([version]) + bytes(7)
    return body + crc16(body).to_bytes(2, "big")


def parse(raw: bytes) -> Descriptor:
    raw = bytes(raw[:DESC_SIZE])
    if len(raw) < DESC_SIZE:
        return Descriptor(0, 0, False, False, "数据不足 16 字节")
    if raw == b"\xFF" * DESC_SIZE:
        return Descriptor(0, 0, False, True, "EEPROM 为空（全 FF），尚未写入板 ID")
    if raw[:4] != MAGIC:
        return Descriptor(0, 0, False, False, "魔数不是 BRD1")
    board_id = int.from_bytes(raw[4:6], "big")
    if crc16(raw[:14]) != int.from_bytes(raw[14:16], "big"):
        return Descriptor(board_id, raw[6], False, False, "CRC 不正确")
    return Descriptor(board_id, raw[6], True, False)
