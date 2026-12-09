"""设备模拟器：一台假的烧录器，实现 docs/protocol.md 的全部命令。

用途：没有硬件时演示和测试上位机。芯片配置是虚构的，不代表真实扩展板上的器件。
"""
from __future__ import annotations

import queue
import random
import struct
import threading
import time

from .. import eeprom
from .. import protocol as P
from ..boards.common import HOST_BUS_PINS
from ..protocol import Cmd, Status
from ..transport import Transport

MB = 1024 * 1024
_RANGE = struct.Struct("<BBHII")


class SimChip:
    def __init__(self, name, chip_id, capacity, erase_block, bus=P.BUS_PARALLEL_NOR, addr_bytes=4,
                 data_width=16, write_align=2, page_size=0, fill=0.5, seed=1, regions=()):
        self.info = P.ChipInfo(
            state=P.SLOT_READY, bus=bus, addr_bytes=addr_bytes, data_width=data_width, capacity=capacity,
            erase_block=erase_block, write_align=write_align, page_size=page_size,
            flags=P.CHIP_F_ERASE_ALL | P.CHIP_F_FLASH_SEMANTICS, chip_id=bytes(chip_id), name=name,
            regions=[P.Region(rid, len(data), rname) for rid, rname, data in regions],
        )
        self.region_data = {rid: bytes(data) for rid, _n, data in regions}
        used = int(capacity * fill) & ~1
        self.mem = bytearray(random.Random(seed).randbytes(used)) + bytearray(b"\xFF") * (capacity - used)

    def phys(self, address: int) -> int:
        """SPI 芯片若只用 3 字节地址，高位被截断：16MB 以上读到的是低 16MB 的镜像。"""
        if self.info.bus == P.BUS_SPI_NOR and self.info.addr_bytes < 4:
            return address & 0xFFFFFF
        return address


def _iqr_chips():
    return {
        1: SimChip("S29GL256P", [0x01, 0x7E, 0x22, 0x01], 32 * MB, 128 * 1024, seed=11,
                   regions=[(2, "S29GL SSR", bytes(range(256)) * 4), (3, "S29GL Lock Register", b"\xFF\xFF")]),
        2: SimChip("MX29GL128", [0xC2, 0x7E, 0x21, 0x01], 16 * MB, 128 * 1024, seed=12,
                   regions=[(1, "MX29GL Security Region", bytes(255 - i for i in range(256)))]),
        4: SimChip("MX29GL640", [0xC2, 0x7E, 0x0C, 0x01], 8 * MB, 64 * 1024, seed=14, fill=0.75),
    }


SCENARIOS = {
    "iqr": ("模拟：IQ-R/Q 扩展板（3 片并口 NOR）", 0x0003, 5, _iqr_chips),
    "tsop": ("模拟：TSOP48/56 适配板（1 片并口 NOR）", 0x0001, 1,
             lambda: {1: SimChip("S29GL512P", [0x01, 0x7E, 0x23, 0x01], 64 * MB, 128 * 1024, seed=21, fill=0.3)}),
    "spi": ("模拟：FX5U 扩展板（SPI W25Q256，4 字节寻址）", 0x0002, 1,
            lambda: {1: SimChip("W25Q256", [0xEF, 0x40, 0x19], 32 * MB, 4096, bus=P.BUS_SPI_NOR, addr_bytes=4,
                                data_width=8, write_align=1, page_size=256, seed=31, fill=0.9)}),
    "spi3": ("模拟：W25Q256 但固件只用 3 字节寻址（应被拒绝）", 0x0002, 1,
             lambda: {1: SimChip("W25Q256", [0xEF, 0x40, 0x19], 32 * MB, 4096, bus=P.BUS_SPI_NOR, addr_bytes=3,
                                 data_width=8, write_align=1, page_size=256, seed=31, fill=0.9)}),
    "blank": ("模拟：EEPROM 未写入板 ID 的新扩展板", None, 5, _iqr_chips),
    "legacy": ("模拟：文本固件（能识别扩展板，不能读写芯片）", 0x0003, 5, _iqr_chips),
}


class SimDevice:
    def __init__(self, scenario: str = "iqr", speed: float = 0.0, chatter: bool = False) -> None:
        title, board_id, slots, chips = SCENARIOS[scenario]
        self.title = title
        self.legacy = scenario == "legacy"
        self.slot_count = slots
        self.chips = chips()
        self.eeprom = bytearray(b"\xFF" * 256)
        if board_id is not None:
            self.eeprom[:16] = eeprom.build(board_id)
        self.speed = speed          # 读写节流：字节/秒，0 表示不限速
        self.erase_ms = 0.0 if not speed else 12.0  # 每个擦除块的耗时
        self.chatter = chatter
        self.out = lambda data: None
        self.pending = lambda: b""
        self._parser = P.FrameParser()
        self._queue: list = []
        self._write = None  # (slot, next_addr, end_addr, crc, expect_crc, start)
        self._last_error = (0, 0)
        self._pins = {net: 1 for net, _m, _g in HOST_BUS_PINS}
        self._manual = False
        self._held = 0
        self._count = 0
        # 供测试断言与注入故障
        self.eeprom_writes = 0
        self.eeid_text_commands = 0
        self.drop_next = 0
        self.corrupt_next = 0
        self.log: list = []

    # ------------------------------------------------------------ 输入

    def feed(self, data: bytes) -> None:
        self._queue.extend(self._parser.feed(data))
        while self._queue:
            item = self._queue.pop(0)
            if item[0] == "text":
                self._handle_text(item[1])
            elif not self.legacy:
                self._handle_frame(item[1], item[2])

    def _abort_requested(self) -> bool:
        data = self.pending()
        if not data:
            return False
        aborted = False
        for item in self._parser.feed(data):
            if item[0] == "frame" and item[1].cmd == Cmd.ABORT:
                self._send(P.response(Cmd.ABORT, item[1].seq))
                aborted = True
            elif item[0] == "frame":
                self._send(P.response(item[1].cmd, item[1].seq, Status.BUSY))
            else:
                self._queue.append(item)
        return aborted

    def _send(self, raw: bytes) -> None:
        self._count += 1
        if self.chatter and self._count % 3 == 0:
            self.out(b"[usb] status: session=1 led_mode=2 manual=%d cdc=1\r\n" % self._manual)
        if self.drop_next:
            self.drop_next -= 1
            return
        if self.corrupt_next and len(raw) > P.HEADER_SIZE:
            self.corrupt_next -= 1
            raw = raw[:-1] + bytes([raw[-1] ^ 0xFF])
        self.out(raw)

    def _delay(self, nbytes: int) -> None:
        if self.speed:
            time.sleep(nbytes / self.speed)

    # ------------------------------------------------------------ 二进制命令

    def _handle_frame(self, frame: P.Frame, bad_crc: bool) -> None:
        if frame.is_response or frame.is_event:
            return
        self.log.append(frame.cmd)
        if bad_crc:
            self._send(P.response(frame.cmd, frame.seq, Status.BAD_CRC))
            return
        handler = self._HANDLERS.get(frame.cmd)
        if handler is None:
            self._send(P.response(frame.cmd, frame.seq, Status.UNSUPPORTED))
            return
        if frame.cmd & 0xFF00 == 0x0200 and self._manual:
            self._safe()  # 芯片命令要用总线，手动拉着的引脚先放掉
        try:
            result = handler(self, frame)
        except (struct.error, IndexError):
            result = Status.BAD_ARG
        if isinstance(result, (bytes, bytearray)):
            self._send(P.response(frame.cmd, frame.seq, Status.OK, bytes(result)))
        else:
            status = Status.OK if result is None else result
            if status != Status.OK:
                self._last_error = (int(status), frame.cmd)
            self._send(P.response(frame.cmd, frame.seq, status))

    def _hello(self, frame):
        return P.DeviceInfo(
            fw_major=2, fw_minor=0, fw_patch=0, slot_count=self.slot_count,
            capabilities=(P.CAP_BOARD | P.CAP_EEPROM_WRITE | P.CAP_CHIP_READ | P.CAP_CHIP_ERASE
                          | P.CAP_CHIP_WRITE | P.CAP_CHIP_CRC | P.CAP_PIN_DIAG | P.CAP_EVENTS),
            name="烧录器（模拟）", build="simulator",
        ).pack()

    def _ping(self, frame):
        return frame.payload

    def _abort(self, frame):
        self._write = None
        self._safe()
        return None

    def _get_last_error(self, frame):
        return struct.pack("<HH", *self._last_error)

    def _board_info(self, frame):
        raw = bytes(self.eeprom[:16])
        d = eeprom.parse(raw)
        return P.BoardInfo(True, d.valid, d.blank, d.board_id, d.version, len(self.eeprom), raw).pack()

    def _eeprom_read(self, frame):
        offset, length = struct.unpack_from("<HH", frame.payload)
        if offset + length > len(self.eeprom):
            return Status.OUT_OF_RANGE
        return bytes(self.eeprom[offset:offset + length])

    def _eeprom_write(self, frame):
        magic, offset, length = struct.unpack_from("<IHH", frame.payload)
        data = frame.payload[8:]
        if magic != P.EEPROM_UNLOCK:
            return Status.LOCKED
        if len(data) != length or offset + length > len(self.eeprom):
            return Status.OUT_OF_RANGE
        self.eeprom[offset:offset + length] = data
        self.eeprom_writes += 1
        return None

    def _scan(self, frame):
        states = [P.SLOT_READY if s in self.chips else P.SLOT_EMPTY for s in range(1, self.slot_count + 1)]
        return bytes([self.slot_count] + states)

    def _chip_info(self, frame):
        chip = self.chips.get(frame.payload[0])
        if chip is None:
            return P.ChipInfo(state=P.SLOT_EMPTY).pack()
        return chip.info.pack()

    def _range(self, frame):
        slot, region, _, address, length = _RANGE.unpack_from(frame.payload)
        chip = self.chips.get(slot)
        if chip is None:
            return None, Status.NO_CHIP
        size = len(chip.region_data[region]) if region else chip.info.capacity
        if region and region not in chip.region_data:
            return None, Status.BAD_ARG
        if length == 0 or address + length > size:
            return None, Status.OUT_OF_RANGE
        return (chip, region, address, length), None

    def _chip_read(self, frame):
        args, err = self._range(frame)
        if err:
            return err
        chip, region, address, length = args
        if length > P.MAX_PAYLOAD:
            return Status.BAD_ARG
        self._delay(length)
        if region:
            data = chip.region_data[region][address:address + length]
        else:
            start = chip.phys(address)
            data = bytes(chip.mem[start:start + length])
        return struct.pack("<I", address) + data

    def _chip_crc(self, frame):
        args, err = self._range(frame)
        if err:
            return err
        chip, _region, address, length = args
        crc, done = 0, 0
        while done < length:
            n = min(256 * 1024, length - done)
            start = chip.phys(address + done)
            crc = P.crc32(bytes(chip.mem[start:start + n]), crc)
            done += n
            self._delay(n / 8)
            if self._abort_requested():
                return Status.ABORTED
            if done < length:
                self._send(P.event(frame.cmd, frame.seq, P.ProgressEvent(0, done, length, address + done).pack()))
        return struct.pack("<I", crc)

    def _blank_check(self, frame):
        args, err = self._range(frame)
        if err:
            return err
        chip, _region, address, length = args
        data = bytes(chip.mem[address:address + length])
        stripped = data.lstrip(b"\xFF")
        if not stripped:
            return struct.pack("<B3xI", 1, 0)
        return struct.pack("<B3xI", 0, address + len(data) - len(stripped))

    def _erase_blocks(self, frame, chip, start, end):
        block = chip.info.erase_block
        total = end - start
        for addr in range(start, end, block):
            if self._abort_requested():
                self._safe()
                return Status.ABORTED
            if self.erase_ms:
                time.sleep(self.erase_ms / 1000.0)
            chip.mem[addr:addr + block] = b"\xFF" * block
            done = addr + block - start
            if done < total:
                self._send(P.event(frame.cmd, frame.seq, P.ProgressEvent(1, done, total, addr + block).pack()))
        return None

    def _erase_range(self, frame):
        args, err = self._range(frame)
        if err:
            return err
        chip, region, address, length = args
        block = chip.info.erase_block
        if region or not block:
            return Status.BAD_ARG
        start = address - address % block
        end = -(-(address + length) // block) * block
        status = self._erase_blocks(frame, chip, start, end)
        return status if status else struct.pack("<II", start, end - start)

    def _erase_all(self, frame):
        slot, _r, _, magic = struct.unpack_from("<BBHI", frame.payload)
        chip = self.chips.get(slot)
        if chip is None:
            return Status.NO_CHIP
        if magic != P.CHIP_ERASE_UNLOCK:
            return Status.LOCKED
        return self._erase_blocks(frame, chip, 0, chip.info.capacity)

    def _write_begin(self, frame):
        slot, _r, _, address, total, crc = struct.unpack_from("<BBHIII", frame.payload)
        chip = self.chips.get(slot)
        if chip is None:
            return Status.NO_CHIP
        align = chip.info.write_align
        if total == 0 or address + total > chip.info.capacity:
            return Status.OUT_OF_RANGE
        if address % align or total % align:
            return Status.BAD_ARG
        self._write = [slot, address, address + total, 0, crc, address, 0]
        return None

    def _write_data(self, frame):
        slot, _r, _, address = struct.unpack_from("<BBHI", frame.payload)
        data = frame.payload[8:]
        w = self._write
        if w is None or w[0] != slot:
            return Status.BAD_STATE
        if address + len(data) == w[1] and w[6] == len(data):
            return struct.pack("<II", w[1] - w[5], w[3])  # 重发的上一块：只重新确认
        if address != w[1] or not data or address + len(data) > w[2]:
            return Status.BAD_STATE
        chip = self.chips[slot]
        start = chip.phys(address)
        old = bytes(chip.mem[start:start + len(data)])
        if int.from_bytes(old, "little") & int.from_bytes(data, "little") != int.from_bytes(data, "little"):
            self._write = None
            return Status.NEEDS_ERASE
        self._delay(len(data) * 2)
        chip.mem[start:start + len(data)] = data
        w[1] += len(data)
        w[3] = P.crc32(data, w[3])
        w[6] = len(data)
        return struct.pack("<II", w[1] - w[5], w[3])

    def _write_end(self, frame):
        w = self._write
        if w is None or w[0] != frame.payload[0]:
            return Status.BAD_STATE
        self._write = None
        if w[1] != w[2] or w[3] != w[4]:
            return Status.VERIFY_ERROR
        return struct.pack("<II", w[1] - w[5], w[3])

    # ------------------------------------------------------------ 引脚

    def _safe(self) -> None:
        self._pins = {net: 1 for net in self._pins}
        self._manual = False
        self._held = 0

    def _set_pin(self, net: str, level: int) -> Status:
        net = net.upper().rstrip("#")
        if net == "WP":
            return Status.WP_HARDWARE
        if net not in self._pins:
            return Status.BAD_ARG
        ce_low = any(self._pins[f"CE{i}"] == 0 for i in range(1, 6))
        if net == "WE" and level == 0 and ce_low:
            return Status.BAD_STATE
        if net.startswith("CE") and level == 0 and self._pins["WE"] == 0:
            return Status.BAD_STATE
        self._pins[net] = level
        self._manual = True
        return Status.OK

    def _hold(self, slot: int) -> Status:
        if not 1 <= slot <= 5:
            return Status.BAD_ARG
        self._safe()
        self._pins[f"CE{slot}"] = 0
        self._manual = True
        self._held = slot
        return Status.OK

    def _pin_status(self) -> P.PinStatus:
        st = P.PinStatus(self._manual, self._held, 5000 if self._manual else 0)
        for net, mcu, _g in HOST_BUS_PINS:
            level = self._pins[net]
            st.pins.append(P.PinState(net, mcu, "输出" if self._manual else "复用", str(level), str(level)))
        return st

    def _pin_safe(self, frame):
        self._safe()
        return None

    def _pin_hold(self, frame):
        return self._hold(frame.payload[0])

    def _pin_set(self, frame):
        net = frame.payload[:8].split(b"\0", 1)[0].decode("ascii", "replace")
        return self._set_pin(net, frame.payload[8])

    def _pin_stat(self, frame):
        return self._pin_status().pack()

    def _pin_id(self, frame):
        slot = frame.payload[0]
        if not 1 <= slot <= self.slot_count:
            return Status.BAD_ARG
        chip = self.chips.get(slot)
        if chip is None:
            return struct.pack("<BB8s32s", P.SLOT_EMPTY, 2, b"\xFF\xFF", b"")
        info = chip.info
        return struct.pack("<BB8s32s", P.SLOT_READY, len(info.chip_id), info.chip_id, info.name.encode())

    _HANDLERS = {
        Cmd.HELLO: _hello, Cmd.PING: _ping, Cmd.ABORT: _abort, Cmd.GET_LAST_ERROR: _get_last_error,
        Cmd.BOARD_INFO: _board_info, Cmd.EEPROM_READ: _eeprom_read, Cmd.EEPROM_WRITE: _eeprom_write,
        Cmd.CHIP_SCAN: _scan, Cmd.CHIP_INFO: _chip_info, Cmd.CHIP_READ: _chip_read, Cmd.CHIP_CRC: _chip_crc,
        Cmd.CHIP_BLANK_CHECK: _blank_check, Cmd.CHIP_ERASE_RANGE: _erase_range, Cmd.CHIP_ERASE_ALL: _erase_all,
        Cmd.CHIP_WRITE_BEGIN: _write_begin, Cmd.CHIP_WRITE_DATA: _write_data, Cmd.CHIP_WRITE_END: _write_end,
        Cmd.PIN_SAFE: _pin_safe, Cmd.PIN_HOLD: _pin_hold, Cmd.PIN_SET: _pin_set, Cmd.PIN_STAT: _pin_stat,
        Cmd.PIN_ID: _pin_id,
    }

    # ------------------------------------------------------------ 文本命令（与现网 usb_cmd.c 对应）

    def _say(self, text: str) -> None:
        self.out((text + "\r\n").encode("utf-8"))

    def _say_probe(self) -> None:
        """只读探测，格式与固件 session.c 的 printf 一致。不写 EEPROM。"""
        raw = bytes(self.eeprom[:16])
        desc = eeprom.parse(raw)
        self._say("[usb] PROBE posted")
        if desc.blank:
            self._say(f"[session] EEPROM UNKNOWN blank=1 ({desc.reason})")
        elif desc.valid:
            self._say(f"[session] EEPROM VALID id=0x{desc.board_id:04X} ({desc.reason})")
        else:
            self._say(f"[session] EEPROM UNKNOWN blank=0 ({desc.reason})")
        for slot in range(1, self.slot_count + 1):
            chip = self.chips.get(slot)
            if chip is None:
                self._say(
                    f"[session] IQR CE{slot} present=0 manuf=0xFFFF device=0xFFFF "
                    "ext=0xFFFF rev=0xFFFF CFI=FFFF FFFF FFFF size=0 erase=0 wb=0 name= (empty)")
                continue
            info = chip.info
            ident = bytes(info.chip_id).ljust(4, b"\x00")
            manuf = int.from_bytes(ident[:2], "big")
            device_id = int.from_bytes(ident[2:4], "big")
            self._say(
                f"[session] IQR CE{slot} present=1 manuf=0x{manuf:04X} device=0x{device_id:04X} "
                f"ext=0x0000 rev=0x0000 CFI=0000 0000 0000 size={info.capacity} erase={info.erase_block} "
                f"wb={info.page_size} name={info.name} (sim)")
        self._say("[usb] session: IQR FLASH ID OK")

    def _handle_text(self, line: str) -> None:
        parts = line.split()
        if not parts:
            return
        cmd = parts[0].upper()
        args = parts[1:]
        if cmd in ("SAFE", "RELEASE", "CERELEASE", "RESTORE"):
            self._safe()
            self._say("[pin] OK SAFE")
        elif cmd in ("HOLD", "CEHOLD", "HOLDCE"):
            ok = args and args[0].isdigit() and self._hold(int(args[0])) == Status.OK
            self._say(f"[pin] OK HOLD slot={args[0]}" if ok else "[pin] ERR HOLD slot")
        elif cmd in ("PIN", "SET"):
            level = {"H": 1, "HIGH": 1, "1": 1, "L": 0, "LOW": 0, "0": 0}.get(args[1].upper()) if len(args) > 1 else None
            if not args or level is None:
                self._say("[pin] ERR SET arg")
                return
            status = self._set_pin(args[0], level)
            names = {Status.OK: f"[pin] OK SET {args[0].upper()}={'H' if level else 'L'}",
                     Status.WP_HARDWARE: "[pin] ERR SET WP is hardwired to VIO",
                     Status.BAD_STATE: "[pin] ERR SET WE low refused while CE low"}
            self._say(names.get(status, "[pin] ERR SET name"))
        elif cmd in ("STAT", "CESTAT", "PINST", "STATUS"):
            st = self._pin_status()
            self._say(f"[pin] STAT manual={int(st.manual)} held_ce={st.held_ce} remain_ms={st.remain_ms}")
            for p in st.pins:
                self._say(f"[pin] NET {p.net} {p.mcu} mode={'OUT' if st.manual else 'AF'} odr={p.odr} idr={p.idr}")
            self._say("[pin] END")
        elif cmd in ("KEEP", "CEKEEP", "KEEPALIVE"):
            pass
        elif cmd in ("ID", "CEID", "IDENTIFY"):
            slot = int(args[0]) if args and args[0].isdigit() else 0
            chip = self.chips.get(slot)
            if not 1 <= slot <= 5:
                self._say("[pin] ERR ID slot")
            elif chip is None:
                self._say(f"[pin] ID slot={slot} EMPTY id=FF FF")
            else:
                self._say(f"[pin] ID slot={slot} {chip.info.name} id={chip.info.id_text}")
        elif cmd == "PROBE":
            self._say_probe()
        elif cmd in ("EEID", "EEID_TSOP", "EEID_IQR"):
            # 上位机永远不应该自动发这两条命令；测试会检查这个计数器
            self.eeid_text_commands += 1
            self.eeprom[:16] = eeprom.build(0x0003 if cmd == "EEID_IQR" else 0x0001)
            self._say(f"[usb] {cmd} write+verify OK, re-probe")
        else:
            self._say(f"[usb] unknown cmd: {line}")


class SimTransport(Transport):
    """把 SimDevice 放在独立线程里运行，表现得像一个串口。"""

    def __init__(self, device: SimDevice) -> None:
        self.device = device
        self.name = device.title
        self._in: queue.Queue = queue.Queue()
        self._out: queue.Queue = queue.Queue()
        self._closed = False
        device.out = self._out.put
        device.pending = self._pending
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _pending(self) -> bytes:
        data = b""
        while True:
            try:
                item = self._in.get_nowait()
            except queue.Empty:
                return data
            if item is None:
                self._closed = True
                return data
            data += item

    def _run(self) -> None:
        while not self._closed:
            item = self._in.get()
            if item is None:
                return
            self.device.feed(item)

    def write(self, data: bytes) -> None:
        if self._closed:
            raise OSError("模拟设备已断开")
        self._in.put(bytes(data))

    def read(self, timeout: float) -> bytes:
        try:
            data = self._out.get(timeout=max(timeout, 0.001))
        except queue.Empty:
            return b""
        while True:
            try:
                data += self._out.get_nowait()
            except queue.Empty:
                return data

    def close(self) -> None:
        self._closed = True
        self._in.put(None)
