"""烧录器二进制帧协议（BP1）的编解码。

规范见 docs/protocol.md。本文件不做任何 I/O，上位机、模拟器和测试共用。
"""
from __future__ import annotations

import binascii
import enum
import struct
from dataclasses import dataclass, field

SYNC = b"\xA5\x5A"
PROTO_VERSION = 1
HEADER_SIZE = 20
MAX_PAYLOAD = 4096
#: 单帧载荷上限，包含 WRITE_DATA 的 8 字节子头
MAX_FRAME_PAYLOAD = MAX_PAYLOAD + 16

FLAG_RESPONSE = 0x80
FLAG_EVENT = 0x40

_HEADER = struct.Struct("<2sBBHHIIH")  # 不含末尾 CRC16
_CRC16 = struct.Struct("<H")

EEPROM_UNLOCK = 0x52574545  # "EEWR"
CHIP_ERASE_UNLOCK = 0x53415245  # "ERAS"


class Cmd(enum.IntEnum):
    HELLO = 0x0001
    PING = 0x0002
    ABORT = 0x0003
    GET_LAST_ERROR = 0x0004

    BOARD_INFO = 0x0101
    EEPROM_READ = 0x0102
    EEPROM_WRITE = 0x0103

    CHIP_SCAN = 0x0201
    CHIP_INFO = 0x0202
    CHIP_READ = 0x0210
    CHIP_CRC = 0x0211
    CHIP_BLANK_CHECK = 0x0212
    CHIP_ERASE_RANGE = 0x0220
    CHIP_ERASE_ALL = 0x0221
    CHIP_WRITE_BEGIN = 0x0230
    CHIP_WRITE_DATA = 0x0231
    CHIP_WRITE_END = 0x0232

    PIN_SAFE = 0x0301
    PIN_HOLD = 0x0302
    PIN_SET = 0x0303
    PIN_STAT = 0x0304
    PIN_ID = 0x0305


class Status(enum.IntEnum):
    OK = 0
    UNSUPPORTED = 1
    BAD_ARG = 2
    OUT_OF_RANGE = 3
    BUSY = 4
    TIMEOUT = 5
    CHIP_ERROR = 6
    VERIFY_ERROR = 7
    NEEDS_ERASE = 8
    ABORTED = 9
    BAD_CRC = 10
    BAD_STATE = 11
    NO_CHIP = 12
    LOCKED = 13
    WP_HARDWARE = 14
    NO_BOARD = 15


STATUS_TEXT = {
    Status.OK: "成功",
    Status.UNSUPPORTED: "固件不支持该命令",
    Status.BAD_ARG: "参数错误",
    Status.OUT_OF_RANGE: "地址或长度超出范围",
    Status.BUSY: "设备忙",
    Status.TIMEOUT: "芯片操作超时",
    Status.CHIP_ERROR: "芯片返回错误",
    Status.VERIFY_ERROR: "校验不一致",
    Status.NEEDS_ERASE: "目标区域需要先擦除",
    Status.ABORTED: "操作已中止",
    Status.BAD_CRC: "数据帧 CRC 错误",
    Status.BAD_STATE: "命令顺序错误",
    Status.NO_CHIP: "该槽位没有可用芯片",
    Status.LOCKED: "缺少解锁参数，操作被拒绝",
    Status.WP_HARDWARE: "WP# 为硬件连接，不能由软件控制",
    Status.NO_BOARD: "未检测到扩展板",
}


def status_text(code: int) -> str:
    try:
        return STATUS_TEXT[Status(code)]
    except ValueError:
        return f"未知状态码 0x{code:04X}"


# 能力位（HELLO 应答）
CAP_BOARD = 1 << 0
CAP_EEPROM_WRITE = 1 << 1
CAP_CHIP_READ = 1 << 2
CAP_CHIP_ERASE = 1 << 3
CAP_CHIP_WRITE = 1 << 4
CAP_CHIP_CRC = 1 << 5
CAP_PIN_DIAG = 1 << 6
CAP_EVENTS = 1 << 7

# 芯片描述 flags
CHIP_F_ERASE_ALL = 1 << 0
CHIP_F_FLASH_SEMANTICS = 1 << 1  # 只能 1→0，改写前必须擦除
CHIP_F_READ_ONLY = 1 << 2

BUS_PARALLEL_NOR = 0
BUS_SPI_NOR = 1
BUS_I2C_EEPROM = 2
BUS_NAMES = {
    BUS_PARALLEL_NOR: "并口 NOR",
    BUS_SPI_NOR: "SPI NOR",
    BUS_I2C_EEPROM: "I2C EEPROM",
}

SLOT_EMPTY = 0
SLOT_READY = 1
SLOT_UNKNOWN = 2


def crc16(data: bytes, crc: int = 0xFFFF) -> int:
    """CRC-16/CCITT-FALSE，与固件 EEPROM 描述符和 Codex V1.0 帧头一致。"""
    for value in data:
        crc ^= value << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def crc32(data: bytes, value: int = 0) -> int:
    return binascii.crc32(data, value) & 0xFFFFFFFF


class ProtocolError(Exception):
    pass


@dataclass(frozen=True)
class Frame:
    cmd: int
    seq: int
    payload: bytes = b""
    flags: int = 0
    status: int = 0
    version: int = PROTO_VERSION

    @property
    def is_response(self) -> bool:
        return bool(self.flags & FLAG_RESPONSE)

    @property
    def is_event(self) -> bool:
        return bool(self.flags & FLAG_EVENT)

    def encode(self) -> bytes:
        if len(self.payload) > MAX_FRAME_PAYLOAD:
            raise ProtocolError("载荷超过单帧上限")
        head = _HEADER.pack(
            SYNC, self.version, self.flags, self.cmd, self.seq & 0xFFFF,
            len(self.payload), crc32(self.payload), self.status,
        )
        return head + _CRC16.pack(crc16(head)) + self.payload


def request(cmd: int, seq: int, payload: bytes = b"") -> bytes:
    return Frame(int(cmd), seq, payload).encode()


def response(cmd: int, seq: int, status: int = 0, payload: bytes = b"") -> bytes:
    return Frame(int(cmd), seq, payload, FLAG_RESPONSE, int(status)).encode()


def event(cmd: int, seq: int, payload: bytes) -> bytes:
    return Frame(int(cmd), seq, payload, FLAG_EVENT).encode()


class FrameParser:
    """从字节流里取帧。帧外的字节按文本行交给 text 回调（固件的调试打印）。

    载荷 CRC 错的帧以 bad_crc=True 交出，由上层决定如何应答。
    """

    def __init__(self) -> None:
        self._buf = bytearray()
        self._text = bytearray()

    def feed(self, data: bytes) -> list:
        """返回 [("frame", Frame, bad_crc) | ("text", str)] 列表。"""
        self._buf += data
        out: list = []
        while True:
            start = self._buf.find(SYNC)
            if start < 0:
                # 末尾可能是半个同步字
                keep = 1 if self._buf.endswith(SYNC[:1]) else 0
                self._take_text(len(self._buf) - keep, out)
                break
            if start:
                self._take_text(start, out)
            if len(self._buf) < HEADER_SIZE:
                break
            head = bytes(self._buf[:HEADER_SIZE])
            _, version, flags, cmd, seq, length, pcrc, status = _HEADER.unpack_from(head)
            if crc16(head[:-2]) != _CRC16.unpack_from(head, HEADER_SIZE - 2)[0] or length > MAX_FRAME_PAYLOAD:
                # 不是帧头：把同步字的第一个字节当文本丢给上层，继续找
                self._take_text(1, out)
                continue
            if len(self._buf) < HEADER_SIZE + length:
                break
            payload = bytes(self._buf[HEADER_SIZE:HEADER_SIZE + length])
            del self._buf[:HEADER_SIZE + length]
            self._flush_text(out)
            out.append(("frame", Frame(cmd, seq, payload, flags, status, version), crc32(payload) != pcrc))
        return out

    def pending_frame_bytes(self) -> int:
        return len(self._buf)

    def _take_text(self, count: int, out: list) -> None:
        if count <= 0:
            return
        self._text += self._buf[:count]
        del self._buf[:count]
        while True:
            idx = self._text.find(b"\n")
            if idx < 0:
                break
            line = self._text[:idx].decode("utf-8", "replace").strip("\r\x00 ")
            del self._text[:idx + 1]
            if line:
                out.append(("text", line))
        if len(self._text) > 512:
            self._text.clear()

    def _flush_text(self, out: list) -> None:
        line = self._text.decode("utf-8", "replace").strip("\r\n\x00 ")
        self._text.clear()
        if line:
            out.append(("text", line))


def _cstr(raw: bytes) -> str:
    return raw.split(b"\0", 1)[0].decode("utf-8", "replace")


def _pad(text: str, size: int) -> bytes:
    return text.encode("utf-8")[:size - 1].ljust(size, b"\0")


# ---------------------------------------------------------------- HELLO

_HELLO = struct.Struct("<BBBBBBHBBHI32s32s")


@dataclass
class DeviceInfo:
    proto_major: int = PROTO_VERSION
    proto_minor: int = 0
    fw_major: int = 0
    fw_minor: int = 0
    fw_patch: int = 0
    max_payload: int = MAX_PAYLOAD
    slot_count: int = 0
    capabilities: int = 0
    name: str = ""
    build: str = ""

    @property
    def fw_version(self) -> str:
        return f"{self.fw_major}.{self.fw_minor}.{self.fw_patch}"

    def pack(self) -> bytes:
        return _HELLO.pack(
            self.proto_major, self.proto_minor, self.fw_major, self.fw_minor, self.fw_patch, 0,
            self.max_payload, self.slot_count, 0, 0, self.capabilities,
            _pad(self.name, 32), _pad(self.build, 32),
        )

    @classmethod
    def unpack(cls, data: bytes) -> "DeviceInfo":
        if len(data) < _HELLO.size:
            raise ProtocolError("HELLO 应答过短")
        f = _HELLO.unpack_from(data)
        return cls(f[0], f[1], f[2], f[3], f[4], f[6], f[7], f[10], _cstr(f[11]), _cstr(f[12]))


# ---------------------------------------------------------------- 扩展板

_BOARD = struct.Struct("<BBBBHBBH16s")


@dataclass
class BoardInfo:
    present: bool = False   # EEPROM 有应答
    valid: bool = False     # 描述符魔数与 CRC 正确
    blank: bool = False     # 全 FF，未写入
    board_id: int = 0
    version: int = 0
    eeprom_size: int = 256
    raw: bytes = b"\xFF" * 16

    def pack(self) -> bytes:
        return _BOARD.pack(self.present, self.valid, self.blank, 0, self.board_id,
                           self.version, 0, self.eeprom_size, self.raw)

    @classmethod
    def unpack(cls, data: bytes) -> "BoardInfo":
        if len(data) < _BOARD.size:
            raise ProtocolError("BOARD_INFO 应答过短")
        f = _BOARD.unpack_from(data)
        return cls(bool(f[0]), bool(f[1]), bool(f[2]), f[4], f[5], f[7], f[8])


# ---------------------------------------------------------------- 芯片描述

_CHIP = struct.Struct("<BBBBIIHHIB8s32sB")
_REGION = struct.Struct("<BI24s")


@dataclass
class Region:
    region_id: int
    length: int
    name: str


@dataclass
class ChipInfo:
    slot: int = 0
    state: int = SLOT_EMPTY
    bus: int = BUS_PARALLEL_NOR
    addr_bytes: int = 3
    data_width: int = 8
    capacity: int = 0
    erase_block: int = 0
    write_align: int = 1
    page_size: int = 0
    flags: int = 0
    chip_id: bytes = b""
    name: str = ""
    regions: list = field(default_factory=list)

    @property
    def ready(self) -> bool:
        return self.state == SLOT_READY and self.capacity > 0

    @property
    def id_text(self) -> str:
        return " ".join(f"{b:02X}" for b in self.chip_id) if self.chip_id else "-"

    @property
    def bus_name(self) -> str:
        return BUS_NAMES.get(self.bus, f"总线类型 {self.bus}")

    @property
    def needs_erase(self) -> bool:
        return bool(self.flags & CHIP_F_FLASH_SEMANTICS) and self.erase_block > 0

    @property
    def addressable(self) -> int:
        """固件声明的地址宽度能覆盖的字节数。"""
        return min(self.capacity, 1 << (8 * self.addr_bytes)) if self.bus == BUS_SPI_NOR else self.capacity

    def pack(self) -> bytes:
        out = _CHIP.pack(
            self.state, self.bus, self.addr_bytes, self.data_width, self.capacity, self.erase_block,
            self.write_align, self.page_size, self.flags, len(self.chip_id),
            self.chip_id[:8].ljust(8, b"\0"), _pad(self.name, 32), len(self.regions),
        )
        for r in self.regions:
            out += _REGION.pack(r.region_id, r.length, _pad(r.name, 24))
        return out

    @classmethod
    def unpack(cls, slot: int, data: bytes) -> "ChipInfo":
        if len(data) < _CHIP.size:
            raise ProtocolError("CHIP_INFO 应答过短")
        f = _CHIP.unpack_from(data)
        info = cls(slot, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[10][:f[9]], _cstr(f[11]))
        offset = _CHIP.size
        for _ in range(f[12]):
            if offset + _REGION.size > len(data):
                break
            rid, length, name = _REGION.unpack_from(data, offset)
            info.regions.append(Region(rid, length, _cstr(name)))
            offset += _REGION.size
        return info


# ---------------------------------------------------------------- 引脚状态

_PIN_HEAD = struct.Struct("<BBHIH")
_PIN_ENTRY = struct.Struct("<8s6sBBB")
PIN_MODES = {0: "输入", 1: "输出", 2: "复用", 3: "模拟"}


@dataclass
class PinState:
    net: str
    mcu: str
    mode: str = ""
    odr: str = "?"
    idr: str = "?"


@dataclass
class PinStatus:
    manual: bool = False
    held_ce: int = 0
    remain_ms: int = 0
    pins: list = field(default_factory=list)

    def pack(self) -> bytes:
        out = _PIN_HEAD.pack(self.manual, self.held_ce, 0, self.remain_ms, len(self.pins))
        for p in self.pins:
            mode = next((k for k, v in PIN_MODES.items() if v == p.mode), 0)
            out += _PIN_ENTRY.pack(_pad(p.net, 8), _pad(p.mcu, 6), mode, int(p.odr), int(p.idr))
        return out

    @classmethod
    def unpack(cls, data: bytes) -> "PinStatus":
        manual, held, _, remain, count = _PIN_HEAD.unpack_from(data)
        st = cls(bool(manual), held, remain)
        offset = _PIN_HEAD.size
        for _ in range(count):
            net, mcu, mode, odr, idr = _PIN_ENTRY.unpack_from(data, offset)
            st.pins.append(PinState(_cstr(net), _cstr(mcu), PIN_MODES.get(mode, str(mode)), str(odr), str(idr)))
            offset += _PIN_ENTRY.size
        return st


# ---------------------------------------------------------------- 进度事件

_EVENT = struct.Struct("<B3xIII")


@dataclass
class ProgressEvent:
    phase: int
    done: int
    total: int
    address: int

    def pack(self) -> bytes:
        return _EVENT.pack(self.phase, self.done, self.total, self.address)

    @classmethod
    def unpack(cls, data: bytes) -> "ProgressEvent":
        return cls(*_EVENT.unpack_from(data))
