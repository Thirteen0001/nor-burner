"""烧录器客户端：一问一答的命令层。

连接时先用二进制 HELLO 探测。固件不应答时改发只读文本命令 PROBE，
用固件打印的板型和芯片识别结果填充界面。这种固件不能读、写、擦芯片。
"""
from __future__ import annotations

import re
import struct
import threading
import time

from . import protocol as P
from .protocol import Cmd, Status
from .transport import Transport

MODE_BINARY = "binary"
MODE_TEXT = "text"


class LinkError(Exception):
    """链路问题：超时、断开。"""


class DeviceError(Exception):
    """设备明确拒绝或报告失败。"""

    def __init__(self, status: int, cmd: int = 0, detail: str = "") -> None:
        self.status = status
        self.cmd = cmd
        text = P.status_text(status)
        if detail:
            text += f"（{detail}）"
        super().__init__(text)


class BurnerClient:
    def __init__(self, transport: Transport, on_text=None) -> None:
        self.transport = transport
        self.on_text = on_text
        self.mode = MODE_BINARY
        self.info = P.DeviceInfo()
        self.text_board: P.BoardInfo | None = None
        self.text_chips: list = []
        self._probe_lines: list = []
        self._recent_text: list = []
        self._probe_cached = False
        self._parser = P.FrameParser()
        self._seq = 0
        self._lock = threading.RLock()
        self._closed = False

    # ------------------------------------------------------------ 连接

    def connect(self) -> P.DeviceInfo:
        with self._lock:
            self._recent_text.clear()
            self._drain(0.3)
            try:
                frame = self._request(Cmd.HELLO, bytes([P.PROTO_VERSION]), timeout=0.8, retries=1, seq=0)
                self.info = P.DeviceInfo.unpack(frame)
                self.mode = MODE_BINARY
                if self.info.proto_major != P.PROTO_VERSION:
                    raise LinkError(
                        f"固件协议版本为 {self.info.proto_major}.{self.info.proto_minor}，"
                        f"本软件支持 {P.PROTO_VERSION}.x。请升级上位机或固件。")
            except LinkError as exc:
                if "协议版本" in str(exc):
                    raise
                # 文本固件会把没有换行的 HELLO 留在行缓冲里，补一个换行让它丢掉
                self.transport.write(b"\r\n")
                self._drain(0.4)
                self.mode = MODE_TEXT
                self.info = P.DeviceInfo(proto_major=0, slot_count=5, capabilities=0,
                                         name="烧录器", build="文本命令")
                self.probe_text()
                if not self._probe_lines and not self.text_chips and self.text_board is None:
                    raise LinkError("设备没有应答。请确认连接的是烧录器的 STM32 USB 口，且固件已运行。")
            return self.info

    def close(self, safe: bool = True) -> None:
        with self._lock:
            if self._closed:
                return
            self._closed = True
            if safe:
                try:
                    self.pin_safe()
                except Exception:
                    pass
            self.transport.close()

    def supports(self, cap: int) -> bool:
        return bool(self.info.capabilities & cap)

    # ------------------------------------------------------------ 帧收发

    def _emit_text(self, line: str) -> None:
        self._recent_text.append(line)
        if len(self._recent_text) > 400:
            del self._recent_text[:-400]
        if self.on_text:
            try:
                self.on_text(line)
            except Exception:
                pass

    def _read_items(self, timeout: float) -> list:
        try:
            data = self.transport.read(timeout)
        except Exception as exc:
            raise LinkError(f"串口读取失败：{exc}") from exc
        return self._parser.feed(data) if data else []

    def _drain(self, duration: float) -> None:
        deadline = time.monotonic() + duration
        while time.monotonic() < deadline:
            for item in self._read_items(0.05):
                if item[0] == "text":
                    self._emit_text(item[1])

    def _drain_quiet(self, quiet: float = 0.35, limit: float = 3.0) -> None:
        """读到连续一段静默为止。开机探测的残留不能当成这次 PROBE 的结果。"""
        deadline = time.monotonic() + limit
        last = time.monotonic()
        while time.monotonic() < deadline:
            got = False
            for item in self._read_items(0.05):
                if item[0] == "text":
                    self._emit_text(item[1])
                    got = True
            if got:
                last = time.monotonic()
            elif time.monotonic() - last >= quiet:
                return

    def _request(self, cmd, payload: bytes = b"", timeout: float = 2.0, retries: int = 0,
                 on_event=None, cancel=None, seq=None) -> bytes:
        if self.mode != MODE_BINARY and cmd != Cmd.HELLO:
            raise DeviceError(Status.UNSUPPORTED, int(cmd), "当前固件不能执行这条命令")
        with self._lock:
            if seq is None:
                self._seq = (self._seq % 0xFFFF) + 1
                seq = self._seq
            raw = P.request(cmd, seq, payload)
            last_error: Exception | None = None
            for _attempt in range(retries + 1):
                try:
                    self.transport.write(raw)
                except Exception as exc:
                    raise LinkError(f"串口写入失败：{exc}") from exc
                try:
                    return self._await(int(cmd), seq, timeout, on_event, cancel)
                except LinkError as exc:
                    last_error = exc
                except DeviceError as exc:
                    if exc.status != Status.BAD_CRC:
                        raise
                    last_error = exc
            raise last_error  # type: ignore[misc]

    def _await(self, cmd: int, seq: int, timeout: float, on_event, cancel) -> bytes:
        deadline = time.monotonic() + timeout
        abort_sent = False
        while True:
            remain = deadline - time.monotonic()
            if remain <= 0:
                raise LinkError(f"等待设备应答超时（命令 0x{cmd:04X}）")
            if cancel is not None and cancel.is_set() and not abort_sent:
                abort_sent = True
                self._seq = (self._seq % 0xFFFF) + 1
                self.transport.write(P.request(Cmd.ABORT, self._seq))
                deadline = max(deadline, time.monotonic() + 5.0)
            for item in self._read_items(min(remain, 0.1)):
                if item[0] == "text":
                    self._emit_text(item[1])
                    continue
                frame, bad_crc = item[1], item[2]
                if frame.cmd != cmd or frame.seq != seq:
                    continue  # 过期应答或 ABORT 的应答
                if bad_crc:
                    raise LinkError("应答帧 CRC 错误")
                if frame.is_event:
                    deadline = time.monotonic() + timeout
                    if on_event:
                        on_event(P.ProgressEvent.unpack(frame.payload))
                    continue
                if not frame.is_response:
                    continue
                if frame.status != Status.OK:
                    raise DeviceError(frame.status, cmd)
                return frame.payload

    # ------------------------------------------------------------ 文本命令（旧固件）

    def _text_command(self, command: str, wait_end: bool = False, timeout: float = 3.0, until=None,
                      quiet: float = 0.0, quiet_done=None) -> list:
        with self._lock:
            if quiet:
                self._drain_quiet(quiet)
            else:
                self._drain(0.02)
            self.transport.write((command + "\r\n").encode("ascii"))
            lines: list = []
            deadline = time.monotonic() + timeout
            last = time.monotonic()
            settle = None
            while time.monotonic() < deadline:
                got = False
                for item in self._read_items(0.05):
                    if item[0] != "text":
                        continue
                    got = True
                    line = item[1]
                    self._emit_text(line)
                    if line.startswith("[usb] status"):
                        continue
                    lines.append(line)
                    if until is not None and until(line):
                        return lines
                    if line.startswith("[pin] END"):
                        return lines
                    if not wait_end and line.startswith(("[pin] OK", "[pin] ERR", "[pin] ID")):
                        settle = time.monotonic() + 0.25
                now = time.monotonic()
                if got:
                    last = now
                if settle is not None and now >= settle:
                    break
                if lines and not wait_end and settle is None and now - last > 0.35:
                    break
                if quiet_done is not None and now - last > 0.8 and quiet_done():
                    break
            return lines

    @staticmethod
    def _check_text(lines: list) -> list:
        for line in lines:
            if line.startswith("[pin] ERR"):
                raise DeviceError(Status.BAD_ARG, 0, line)
        return lines

    # ------------------------------------------------------------ 系统

    def ping(self) -> None:
        if self.mode == MODE_TEXT:
            # 文本固件对 KEEP 不回应，只刷新它的通信超时
            with self._lock:
                try:
                    self.transport.write(b"KEEP\r\n")
                except Exception as exc:
                    raise LinkError(f"串口写入失败：{exc}") from exc
                self._drain(0.03)
        else:
            self._request(Cmd.PING, b"", timeout=1.0)

    # ------------------------------------------------------------ 扩展板

    _PROBE_DONE = (
        "session: FLASH ID OK",
        "session: FLASH ID FAIL",
        "session: IQR FLASH ID OK",
        "session: IQR FLASH ID FAIL",
        "session: FX5U CTRL OK",
        "session: FX5U CTRL FAIL",
        "unknown cmd",
    )

    def probe_text(self) -> None:
        """向文本固件发 PROBE。这条命令只读 EEPROM 和芯片 ID，不写板 ID。

        固件上电就会自己探测一次。串口里可能还留着那次的 “FLASH ID OK”。
        必须先把残留读完，并且只认本次 PROBE 开始之后的结束标记。
        """
        started = False

        def until(line: str) -> bool:
            nonlocal started
            if "PROBE posted" in line or "session: probe begin" in line:
                started = True
                return False
            if "unknown cmd" in line and not started:
                return True
            if not started:
                return False
            return any(key in line for key in self._PROBE_DONE if key != "unknown cmd")

        def quiet_done() -> bool:
            # 开机探测的结果已经在缓冲区里，而这次 PROBE 没有开头，就不要再空等。
            if started:
                return False
            board, chips = parse_text_probe(self._recent_text)
            return board is not None or bool(chips)

        lines = self._text_command(
            "PROBE", wait_end=True, timeout=15.0, until=until, quiet=0.35, quiet_done=quiet_done)
        self._probe_lines = lines
        self.apply_identification()
        self._probe_cached = True

    def apply_identification(self) -> bool:
        """用连接以来看到的全部文本重新识别。芯片行即使出现在 PROBE 之前也算数。"""
        with self._lock:
            lines = list(self._recent_text)
        board, chips = parse_text_probe(lines)
        changed = board != self.text_board or chips != self.text_chips
        self.text_board, self.text_chips = board, chips
        if self.text_board is not None:
            self.info.capabilities |= P.CAP_BOARD
        return changed

    def apply_identification_from(self, line: str) -> bool:
        if not any(key in line for key in ("EEPROM ", "FLASH OK", "FLASH FAIL", "[nor] CE", "IQR CE")):
            return False
        return self.apply_identification()

    def board_info(self) -> P.BoardInfo:
        return P.BoardInfo.unpack(self._request(Cmd.BOARD_INFO, retries=1))

    def eeprom_read(self, offset: int, length: int) -> bytes:
        return self._request(Cmd.EEPROM_READ, struct.pack("<HH", offset, length), retries=1)

    def eeprom_write(self, offset: int, data: bytes) -> None:
        """只在用户显式确认后调用。固件写入后自行回读校验。"""
        self._request(Cmd.EEPROM_WRITE, struct.pack("<IHH", P.EEPROM_UNLOCK, offset, len(data)) + data,
                      timeout=10.0)

    # ------------------------------------------------------------ 芯片

    def scan(self) -> list:
        return list(self._request(Cmd.CHIP_SCAN, timeout=15.0)[1:])

    def chip_info(self, slot: int) -> P.ChipInfo:
        return P.ChipInfo.unpack(slot, self._request(Cmd.CHIP_INFO, bytes([slot]), timeout=8.0, retries=1))

    def chips(self, rescan: bool = True) -> list:
        if rescan:
            self.scan()
        return [self.chip_info(slot) for slot in range(1, self.info.slot_count + 1)]

    def read(self, slot: int, address: int, length: int, region: int = 0) -> bytes:
        data = self._request(Cmd.CHIP_READ, struct.pack("<BBHII", slot, region, 0, address, length),
                             timeout=10.0, retries=2)
        got_addr = struct.unpack_from("<I", data)[0]
        body = data[4:]
        if got_addr != address or len(body) != length:
            raise LinkError(f"读取应答不匹配：请求 0x{address:08X}+{length}，"
                            f"收到 0x{got_addr:08X}+{len(body)}")
        return body

    def crc(self, slot: int, address: int, length: int, cancel=None, on_event=None) -> int:
        data = self._request(Cmd.CHIP_CRC, struct.pack("<BBHII", slot, 0, 0, address, length),
                             timeout=60.0, cancel=cancel, on_event=on_event)
        return struct.unpack_from("<I", data)[0]

    def blank_check(self, slot: int, address: int, length: int):
        data = self._request(Cmd.CHIP_BLANK_CHECK, struct.pack("<BBHII", slot, 0, 0, address, length),
                             timeout=60.0)
        blank, first = struct.unpack_from("<B3xI", data)
        return bool(blank), first

    def erase_range(self, slot: int, address: int, length: int, cancel=None, on_event=None) -> tuple:
        data = self._request(Cmd.CHIP_ERASE_RANGE, struct.pack("<BBHII", slot, 0, 0, address, length),
                             timeout=60.0, cancel=cancel, on_event=on_event)
        return struct.unpack_from("<II", data)

    def erase_all(self, slot: int, cancel=None, on_event=None) -> None:
        self._request(Cmd.CHIP_ERASE_ALL, struct.pack("<BBHI", slot, 0, 0, P.CHIP_ERASE_UNLOCK),
                      timeout=600.0, cancel=cancel, on_event=on_event)

    def write_begin(self, slot: int, address: int, total: int, total_crc: int) -> None:
        self._request(Cmd.CHIP_WRITE_BEGIN, struct.pack("<BBHIII", slot, 0, 0, address, total, total_crc),
                      timeout=10.0)

    def write_data(self, slot: int, address: int, data: bytes) -> tuple:
        """返回 (设备累计已写字节数, 设备累计 CRC32)。超时重发是安全的：固件按地址去重。"""
        out = self._request(Cmd.CHIP_WRITE_DATA, struct.pack("<BBHI", slot, 0, 0, address) + data,
                            timeout=15.0, retries=2)
        return struct.unpack_from("<II", out)

    def write_end(self, slot: int) -> tuple:
        return struct.unpack_from("<II", self._request(Cmd.CHIP_WRITE_END, bytes([slot]), timeout=10.0))

    def abort(self) -> None:
        try:
            self._request(Cmd.ABORT, timeout=2.0)
        except (LinkError, DeviceError):
            pass

    # ------------------------------------------------------------ 引脚诊断

    def pin_safe(self) -> list:
        if self.mode == MODE_TEXT:
            return self._text_command("SAFE")
        self._request(Cmd.PIN_SAFE, timeout=3.0)
        return ["已回到安全态"]

    def pin_hold(self, slot: int) -> list:
        if self.mode == MODE_TEXT:
            return self._check_text(self._text_command(f"HOLD {slot}"))
        self._request(Cmd.PIN_HOLD, bytes([slot]), timeout=3.0)
        return [f"CE{slot} 已拉低并保持"]

    def pin_set(self, net: str, high: bool) -> list:
        if self.mode == MODE_TEXT:
            return self._check_text(self._text_command(f"PIN {net} {'H' if high else 'L'}"))
        self._request(Cmd.PIN_SET, net.encode("ascii")[:7].ljust(8, b"\0") + bytes([1 if high else 0]),
                      timeout=3.0)
        return [f"{net} 已置{'高' if high else '低'}"]

    def pin_stat(self) -> P.PinStatus:
        if self.mode == MODE_TEXT:
            return parse_text_stat(self._text_command("STAT", wait_end=True, timeout=5.0))
        return P.PinStatus.unpack(self._request(Cmd.PIN_STAT, timeout=3.0, retries=1))

    def pin_ident(self, slot: int) -> list:
        """只读识别：只发 CFI/ID 读取，不擦不写。"""
        if self.mode == MODE_TEXT:
            return self._check_text(self._text_command(f"ID {slot}", timeout=8.0))
        data = self._request(Cmd.PIN_ID, bytes([slot]), timeout=8.0)
        state, id_len = struct.unpack_from("<BB", data)
        chip_id = data[2:2 + id_len]
        name = data[10:42].split(b"\0", 1)[0].decode("utf-8", "replace")
        if state != P.SLOT_READY:
            return [f"槽 {slot}：未识别到芯片（ID {' '.join(f'{b:02X}' for b in chip_id) or '-'}）"]
        return [f"槽 {slot}：{name}  ID {' '.join(f'{b:02X}' for b in chip_id)}"]


_EEPROM_VALID = re.compile(r"EEPROM VALID id=0x([0-9A-Fa-f]+)")
_EEPROM_UNKNOWN = re.compile(r"EEPROM UNKNOWN blank=(\d+)")
_IQR_SLOT = re.compile(
    r"IQR CE(\d+) present=(\d+) manuf=0x([0-9A-Fa-f]+) device=0x([0-9A-Fa-f]+)"
    r"(?: ext=0x([0-9A-Fa-f]+) rev=0x([0-9A-Fa-f]+))?"
    r".*?size=(\d+) erase=(\d+)"
    r"(?:.*?name=(.*?) \()?"
)
_FLASH_OK = re.compile(
    r"FLASH OK manuf=0x([0-9A-Fa-f]+) device=0x([0-9A-Fa-f]+) CE(\d+) size=(\d+) erase=(\d+)"
)
_NOR_AUTO = re.compile(
    r"\[nor\] CE(\d+) autoselect manuf=0x([0-9A-Fa-f]+) device=0x([0-9A-Fa-f]+)"
    r"(?: ext=0x([0-9A-Fa-f]+))?"
)
_NOR_SIZE = re.compile(r"\[nor\] CE(\d+) CFI\b.*?size=(\d+)")


def _chip_from_id(slot: int, manuf: int, device_id: int, size: int, erase: int, name: str,
                  ext: int | None = None, rev: int | None = None, present: bool = True) -> P.ChipInfo:
    ready = present and size > 0
    chip_id = b""
    if ready:
        chip_id = manuf.to_bytes(2, "big") + device_id.to_bytes(2, "big")
        if ext is not None:
            chip_id += ext.to_bytes(2, "big") + (rev or 0).to_bytes(2, "big")
    return P.ChipInfo(
        slot=slot, state=P.SLOT_READY if ready else P.SLOT_EMPTY, bus=P.BUS_PARALLEL_NOR,
        addr_bytes=4, data_width=16, capacity=size if ready else 0, erase_block=erase if ready else 0,
        write_align=2, chip_id=chip_id, name=name if ready else "",
    )


def parse_text_probe(lines: list) -> tuple:
    """从固件 PROBE 的文本里取出板型和芯片。没有这些行时板型为 None。"""
    board = None
    for line in lines:
        valid = _EEPROM_VALID.search(line)
        if valid:
            board = P.BoardInfo(True, True, False, int(valid.group(1), 16), 0, 256, b"")
            continue
        unknown = _EEPROM_UNKNOWN.search(line)
        if unknown:
            blank = unknown.group(1) != "0"
            board = P.BoardInfo(True, False, blank, 0, 0, 256, b"\xFF" * 16 if blank else b"")
            continue
        if "EEPROM ABSENT" in line or "EEPROM ERROR" in line:
            board = P.BoardInfo(False, False, False, 0, 0, 256, b"")
    chips = []
    for line in lines:
        slot = _IQR_SLOT.search(line)
        if not slot:
            continue
        ext = int(slot.group(5), 16) if slot.group(5) else None
        rev = int(slot.group(6), 16) if slot.group(6) else None
        chips.append(_chip_from_id(
            int(slot.group(1)), int(slot.group(3), 16), int(slot.group(4), 16),
            int(slot.group(7)), int(slot.group(8)), (slot.group(9) or "").strip(),
            ext, rev, slot.group(2) != "0"))
    if not chips:
        for line in lines:
            flash = _FLASH_OK.search(line)
            if not flash:
                continue
            manuf = int(flash.group(1), 16)
            device_id = int(flash.group(2), 16)
            size = int(flash.group(4))
            chips.append(_chip_from_id(
                int(flash.group(3)), manuf, device_id, size, int(flash.group(5)),
                _nor_name(manuf, device_id, size)))
    if not chips:
        sizes = {}
        for line in lines:
            sized = _NOR_SIZE.search(line)
            if sized:
                sizes[int(sized.group(1))] = int(sized.group(2))
        for line in lines:
            auto = _NOR_AUTO.search(line)
            if not auto:
                continue
            slot = int(auto.group(1))
            ext = int(auto.group(4), 16) if auto.group(4) else None
            manuf = int(auto.group(2), 16)
            device_id = int(auto.group(3), 16)
            size = sizes.get(slot, 0)
            chips.append(_chip_from_id(
                slot, manuf, device_id, size, 128 * 1024,
                _nor_name(manuf, device_id, size, ext), ext))
    by_slot = {}
    for chip in chips:
        by_slot[chip.slot] = chip
    return board, [by_slot[slot] for slot in sorted(by_slot)]


# 器件号 227E 的并行 NOR。0x0E 的扩展 ID 是容量/系列，厂家号决定前缀。
_NOR_VENDORS = {
    0x0001: "S29",
    0x00C2: "MX29",
    0x001C: "EN29",
    0x009D: "IS29",
    0x00EF: "W29",
    0x00C8: "GD29",
}
_NOR_EXT = {
    0x2248: "GL02G",
    0x2228: "GL01G",
    0x2223: "GL512",
    0x2222: "GL256",
    0x2221: "GL128",
    0x2240: "GL01G",
    0x2239: "GL512",
    0x2238: "GL256",
    0x2237: "GL128",
    0x2213: "GL064",
    0x2202: "JL064",
    0x220A: "JL032",
}


def _nor_name(manuf: int, device_id: int, size: int, ext: int | None = None) -> str:
    if device_id == 0x227E and ext is not None:
        if manuf in (0x0001, 0x01) and ext == 0x2248:
            return "S70GL02G"
        prefix = _NOR_VENDORS.get(manuf)
        family = _NOR_EXT.get(ext)
        if prefix and family:
            return prefix + family
    # 文本日志没有扩展 ID 时，16MB 的 227E 仍按厂家号区分。
    if device_id == 0x227E and size == 16 * 1024 * 1024:
        if manuf in (0x0001, 0x01):
            return "S29GL128"
        if manuf in (0x00C2, 0xC2):
            return "MX29GL128"
    return f"NOR {manuf:04X}/{device_id:04X}"


def parse_text_stat(lines: list) -> P.PinStatus:
    """解析文本固件 STAT 的输出（[pin] STAT k=v ... / [pin] NET net mcu k=v ...）。"""
    status = P.PinStatus()
    for line in lines:
        parts = line.split()
        if line.startswith("[pin] STAT"):
            kv = dict(tok.split("=", 1) for tok in parts if "=" in tok)
            status.manual = kv.get("manual", "0") not in ("0", "")
            try:
                status.held_ce = int(kv.get("held_ce", "0"), 0)
                status.remain_ms = int(kv.get("remain_ms", "0") or 0)
            except ValueError:
                pass
        elif line.startswith("[pin] NET") and len(parts) >= 4:
            kv = dict(tok.split("=", 1) for tok in parts[4:] if "=" in tok)
            status.pins.append(P.PinState(parts[2], parts[3], kv.get("mode", ""),
                                          kv.get("odr", "?"), kv.get("idr", "?")))
    return status
