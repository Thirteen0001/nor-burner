"""烧录流程编排：把一次操作拆成步骤依次下发，并核对结果。

上位机不碰芯片时序；这里只决定发什么命令、按什么顺序、怎样判定成功。
"""
from __future__ import annotations

import json
import os
import time
from dataclasses import dataclass, field

from . import protocol as P
from .client import BurnerClient, DeviceError
from .progress import Progress, format_bytes

CRC_CHUNK = 256 * 1024
ERASE_CALL_BYTES = 64 * 1024
SPI_3BYTE_LIMIT = 1 << 24


class FlowError(Exception):
    """流程层面的拒绝或失败，消息直接给用户看。"""


class Cancelled(Exception):
    pass


def _noop(_p: Progress) -> None:
    pass


def _check_cancel(cancel) -> None:
    if cancel is not None and cancel.is_set():
        raise Cancelled()


def check_range(chip: P.ChipInfo, start: int, length: int, what: str = "操作") -> None:
    if not chip.ready:
        raise FlowError(f"槽 {chip.slot} 没有可用芯片。")
    if length <= 0:
        raise FlowError(f"{what}长度为 0。")
    if start < 0 or start + length > chip.capacity:
        raise FlowError(f"{what}范围 0x{start:08X}–0x{start + length - 1:08X} 超出芯片容量 "
                        f"{format_bytes(chip.capacity)}。")
    if start + length > chip.addressable:
        raise FlowError(
            f"{chip.name} 容量为 {format_bytes(chip.capacity)}，但固件声明只用 {chip.addr_bytes} 字节寻址，"
            f"只能覆盖前 {format_bytes(chip.addressable)}。超过 16MB 的 SPI Flash 必须使用 4 字节寻址，"
            f"否则高地址会读写到低 16MB 的镜像。已拒绝{what}，请先升级固件。")


def _chunk_size(client: BurnerClient, chip: P.ChipInfo) -> int:
    size = min(client.info.max_payload or P.MAX_PAYLOAD, P.MAX_PAYLOAD)
    align = max(chip.write_align, 1)
    return max(align, size - size % align)


# ---------------------------------------------------------------- 读取

@dataclass
class ReadResult:
    length: int
    crc32: int
    path: str


def read_range(client, chip, start, length, progress=_noop, cancel=None, step=(1, 1), phase="读取",
               region=0, sink=None) -> tuple:
    """按块读取 [start, start+length)，返回 (数据或 None, CRC32)。给了 sink 就边读边写，不占内存。"""
    chunk = min(client.info.max_payload or P.MAX_PAYLOAD, P.MAX_PAYLOAD)
    buf = None if sink else bytearray()
    crc, done = 0, 0
    progress(Progress(phase, 0, length, start, *step))
    while done < length:
        _check_cancel(cancel)
        n = min(chunk, length - done)
        data = client.read(chip.slot, start + done, n, region)
        if sink:
            sink(data)
        else:
            buf += data
        crc = P.crc32(data, crc)
        done += n
        progress(Progress(phase, done, length, start + done, *step))
    if done != length:
        raise FlowError(f"读取不完整：应读 {length} 字节，实际 {done} 字节。")
    return (bytes(buf) if buf is not None else None), crc


def read_to_file(client, chip, path, start=0, length=None, progress=_noop, cancel=None, step=(1, 1),
                 phase="读取", region=0, region_length=None) -> ReadResult:
    """完整读取到文件。先写 .part，全部读完且长度核对无误后才改名；失败不留半截文件。"""
    if region:
        length = region_length
    else:
        if length is None:
            length = chip.capacity - start
        check_range(chip, start, length, "读取")
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    part = path + ".part"
    try:
        with open(part, "wb") as f:
            _, crc = read_range(client, chip, start, length, progress, cancel, step, phase, region, f.write)
            f.flush()
            os.fsync(f.fileno())
        if os.path.getsize(part) != length:
            raise FlowError(f"文件长度 {os.path.getsize(part)} 与应读长度 {length} 不一致。")
        os.replace(part, path)
    except BaseException:
        try:
            os.remove(part)
        except OSError:
            pass
        raise
    return ReadResult(length, crc, path)


def write_read_record(result: ReadResult, chip: P.ChipInfo, client: BurnerClient, board_text: str,
                      start: int = 0) -> str:
    """在读出文件旁边存一份记录，方便以后确认这个 bin 是从哪片芯片读的。"""
    record = {
        "文件": os.path.basename(result.path),
        "时间": time.strftime("%Y-%m-%d %H:%M:%S"),
        "扩展板": board_text,
        "槽位": chip.slot,
        "芯片": chip.name,
        "芯片ID": chip.id_text,
        "芯片容量": chip.capacity,
        "起始地址": f"0x{start:08X}",
        "长度": result.length,
        "CRC32": f"0x{result.crc32:08X}",
        "固件版本": client.info.fw_version,
        "连接": client.transport.name,
    }
    path = result.path + ".json"
    with open(path, "w", encoding="utf-8") as f:
        json.dump(record, f, ensure_ascii=False, indent=2)
    return path


# ---------------------------------------------------------------- 擦除

def erase_span(chip: P.ChipInfo, start: int, length: int) -> tuple:
    """擦除只能按块进行：返回实际会被擦掉的 (起始, 长度)。"""
    block = chip.erase_block
    if not block:
        return start, 0
    first = start - start % block
    last = -(-(start + length) // block) * block
    return first, min(last, chip.capacity) - first


def erase(client, chip, start, length, progress=_noop, cancel=None, step=(1, 1), blank_check=True) -> tuple:
    check_range(chip, start, length, "擦除")
    if not chip.erase_block:
        raise FlowError(f"{chip.name} 没有擦除操作（固件报告擦除块大小为 0）。")
    first, total = erase_span(chip, start, length)
    per_call = max(chip.erase_block, ERASE_CALL_BYTES - ERASE_CALL_BYTES % chip.erase_block)
    done = 0
    progress(Progress("擦除", 0, total, first, *step))
    while done < total:
        _check_cancel(cancel)
        n = min(per_call, total - done)
        base = done

        def on_event(ev, base=base):
            progress(Progress("擦除", base + ev.done, total, ev.address, *step))

        try:
            client.erase_range(chip.slot, first + done, n, cancel=cancel, on_event=on_event)
        except DeviceError as exc:
            if exc.status == P.Status.ABORTED:
                raise Cancelled() from exc
            raise
        if blank_check:
            blank, bad = client.blank_check(chip.slot, first + done, n)
            if not blank:
                raise FlowError(f"擦除后查空失败：地址 0x{bad:08X} 不是 FF。芯片可能有写保护或已损坏。")
        done += n
        progress(Progress("擦除", done, total, first + done, *step))
    return first, total


# ---------------------------------------------------------------- 校验

@dataclass
class Mismatch:
    address: int
    expected: int
    actual: int

    def __str__(self) -> str:
        return f"地址 0x{self.address:08X}：文件 0x{self.expected:02X}，芯片 0x{self.actual:02X}"


def first_difference(a: bytes, b: bytes) -> int:
    """返回第一个不同字节的下标；相同返回 -1。"""
    if a == b:
        return -1
    x = (int.from_bytes(a, "little") ^ int.from_bytes(b, "little")).to_bytes(len(a), "little")
    return len(x) - len(x.lstrip(b"\0"))


def verify(client, chip, data: bytes, start: int, progress=_noop, cancel=None, step=(1, 1),
           byte_compare=False) -> Mismatch | None:
    """把 data 与芯片内容比对。默认让固件就地算 CRC（快）；byte_compare 则逐字节回读。"""
    length = len(data)
    check_range(chip, start, length, "校验")
    use_crc = not byte_compare and client.supports(P.CAP_CHIP_CRC)
    phase = "校验" if use_crc else "回读比对"
    done = 0
    progress(Progress(phase, 0, length, start, *step))
    while done < length:
        _check_cancel(cancel)
        n = min(CRC_CHUNK, length - done)
        expect = data[done:done + n]
        if use_crc:
            try:
                same = client.crc(chip.slot, start + done, n, cancel=cancel) == P.crc32(expect)
            except DeviceError as exc:
                if exc.status == P.Status.ABORTED:
                    raise Cancelled() from exc
                raise
            actual = None if same else read_range(client, chip, start + done, n, cancel=cancel)[0]
        else:
            base = done
            actual = read_range(
                client, chip, start + done, n, cancel=cancel,
                progress=lambda p, base=base: progress(Progress(phase, base + p.done, length, p.address, *step)))[0]
        if actual is not None:
            idx = first_difference(expect, actual)
            if idx >= 0:
                return Mismatch(start + done + idx, expect[idx], actual[idx])
        done += n
        progress(Progress(phase, done, length, start + done, *step))
    return None


# ---------------------------------------------------------------- 写入

def first_unprogrammable(have: bytes, want: bytes) -> int:
    """Flash 只能把 1 写成 0。返回第一个需要 0→1 的字节下标；都能直接写返回 -1。"""
    h = int.from_bytes(have, "little")
    w = int.from_bytes(want, "little")
    bad = w & ~h
    if not bad:
        return -1
    x = bad.to_bytes(len(want), "little")
    return len(x) - len(x.lstrip(b"\0"))


@dataclass
class WritePlan:
    data: bytes
    start: int
    erase_first: bool
    verify: bool
    byte_compare: bool = False
    backup_path: str | None = None
    erase_start: int = 0
    erase_length: int = 0
    padded: int = 0
    notes: list = field(default_factory=list)

    @property
    def length(self) -> int:
        return len(self.data)

    @property
    def phases(self) -> list:
        out = []
        if self.backup_path:
            out.append("备份")
        out.append("擦除" if self.erase_first else "可写性检查")
        out.append("写入")
        if self.verify:
            out.append("校验")
        return out


def plan_write(chip: P.ChipInfo, data: bytes, start: int = 0, erase_first: bool = True, verify: bool = True,
               byte_compare: bool = False, backup_path: str | None = None) -> WritePlan:
    """写入前的全部检查。不发任何命令；返回的 notes 用于在确认框里告诉用户会发生什么。"""
    if not data:
        raise FlowError("输入文件是空的。")
    if chip.flags & P.CHIP_F_READ_ONLY:
        raise FlowError(f"{chip.name} 被固件标记为只读。")
    align = max(chip.write_align, 1)
    if start % align:
        raise FlowError(f"起始地址必须是 {align} 的倍数。")
    plan = WritePlan(bytes(data), start, erase_first and chip.erase_block > 0, verify, byte_compare, backup_path)
    if len(data) % align:
        plan.padded = align - len(data) % align
        plan.data = bytes(data) + b"\xFF" * plan.padded
        plan.notes.append(f"文件长度不是 {align} 字节的倍数，末尾补 {plan.padded} 个 FF。")
    if start + plan.length > chip.capacity:
        raise FlowError(f"文件 {format_bytes(len(data))} 从 0x{start:08X} 写入会超出芯片容量 "
                        f"{format_bytes(chip.capacity)}，已拒绝。")
    check_range(chip, start, plan.length, "写入")
    if plan.length < chip.capacity:
        plan.notes.append(f"文件小于芯片容量：只写 0x{start:08X}–0x{start + plan.length - 1:08X}，"
                          f"其余区域不动。")
    if erase_first and not chip.erase_block:
        plan.notes.append("该芯片不需要擦除，直接写入。")
    if plan.erase_first:
        plan.erase_start, plan.erase_length = erase_span(chip, start, plan.length)
        extra = plan.erase_length - plan.length
        if extra:
            plan.notes.append(
                f"擦除按 {format_bytes(chip.erase_block)} 的块进行：实际擦除 0x{plan.erase_start:08X}–"
                f"0x{plan.erase_start + plan.erase_length - 1:08X}，比文件多 {format_bytes(extra)}，"
                f"这部分原有数据会被清空。")
    elif chip.needs_erase:
        plan.notes.append("未勾选写入前擦除：先检查目标区域能否直接写入（Flash 只能把 1 写成 0），"
                          "不能则停止，不会写入任何数据。")
    return plan


@dataclass
class WriteResult:
    length: int
    crc32: int
    verified: bool
    backup: ReadResult | None = None


def write(client, chip, plan: WritePlan, progress=_noop, cancel=None, log=lambda s: None) -> WriteResult:
    phases = plan.phases
    steps = len(phases)
    step = 0
    backup = None

    if plan.backup_path:
        step += 1
        b_start, b_len = (plan.erase_start, plan.erase_length) if plan.erase_first else (plan.start, plan.length)
        log(f"备份将被改动的区域 0x{b_start:08X}+{format_bytes(b_len)} 到 {plan.backup_path}")
        backup = read_to_file(client, chip, plan.backup_path, b_start, b_len, progress, cancel,
                              (step, steps), "备份")

    step += 1
    if plan.erase_first:
        log(f"擦除 0x{plan.erase_start:08X}+{format_bytes(plan.erase_length)}")
        erase(client, chip, plan.erase_start, plan.erase_length, progress, cancel, (step, steps))
    elif chip.needs_erase:
        log("检查目标区域能否直接写入")
        offset = 0

        def check(data: bytes) -> None:
            nonlocal offset
            idx = first_unprogrammable(data, plan.data[offset:offset + len(data)])
            if idx >= 0:
                addr = plan.start + offset + idx
                raise FlowError(
                    f"地址 0x{addr:08X} 需要先擦除才能写入（芯片现为 0x{data[idx]:02X}，"
                    f"文件为 0x{plan.data[offset + idx]:02X}）。没有写入任何数据。"
                    f"请勾选「写入前擦除」，或先擦除该区域。")
            offset += len(data)

        read_range(client, chip, plan.start, plan.length, progress, cancel, (step, steps), "可写性检查",
                   sink=check)
    else:
        progress(Progress("可写性检查", 1, 1, plan.start, step, steps))

    step += 1
    total = plan.length
    total_crc = P.crc32(plan.data)
    chunk = _chunk_size(client, chip)
    log(f"写入 0x{plan.start:08X}+{format_bytes(total)}，CRC32=0x{total_crc:08X}")
    progress(Progress("写入", 0, total, plan.start, step, steps))
    try:
        client.write_begin(chip.slot, plan.start, total, total_crc)
        done, running = 0, 0
        while done < total:
            _check_cancel(cancel)
            block = plan.data[done:done + chunk]
            dev_total, dev_crc = client.write_data(chip.slot, plan.start + done, block)
            done += len(block)
            running = P.crc32(block, running)
            if dev_total != done or dev_crc != running:
                raise FlowError(f"写入确认不一致（地址 0x{plan.start + done:08X}）：上位机已发 {done} 字节 "
                                f"CRC 0x{running:08X}，设备报告 {dev_total} 字节 CRC 0x{dev_crc:08X}。")
            progress(Progress("写入", done, total, plan.start + done, step, steps))
        dev_total, dev_crc = client.write_end(chip.slot)
        if dev_total != total or dev_crc != total_crc:
            raise FlowError("写入结束确认不一致，数据可能不完整。")
    except BaseException:
        client.abort()  # 让固件结束写会话并回到安全态
        raise

    verified = False
    if plan.verify:
        step += 1
        mismatch = verify(client, chip, plan.data, plan.start, progress, cancel, (step, steps), plan.byte_compare)
        if mismatch:
            raise FlowError(f"写入后校验失败。{mismatch}")
        verified = True
    return WriteResult(total, total_crc, verified, backup)


# ---------------------------------------------------------------- 查空

def blank_check(client, chip, progress=_noop, cancel=None, step=(1, 1)) -> int | None:
    """整片查空。返回第一个不是 FF 的地址；全空返回 None。"""
    total = chip.addressable
    check_range(chip, 0, total, "查空")
    done = 0
    progress(Progress("查空", 0, total, 0, *step))
    while done < total:
        _check_cancel(cancel)
        n = min(1024 * 1024, total - done)
        blank, address = client.blank_check(chip.slot, done, n)
        if not blank:
            return address
        done += n
        progress(Progress("查空", done, total, done, *step))
    return None
