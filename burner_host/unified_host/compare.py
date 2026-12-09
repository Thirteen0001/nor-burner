"""两个 bin 文件的块地图对比（移植自旧版 FileComparePage 的分析逻辑）。"""
from __future__ import annotations

import csv
import io
import re
from dataclasses import dataclass, field

from .protocol import crc32

KIND_BLANK = "双方空白"
KIND_SAME = "相同有效"
KIND_DIFF = "内容不同"
KIND_ONLY_A = "仅A有效"
KIND_ONLY_B = "仅B有效"
KIND_RAW = "原始差异"

EXPLAIN = {
    KIND_BLANK: "两边都是 FF，可忽略。",
    KIND_SAME: "两边都有数据且完全一致。",
    KIND_DIFF: "两边都有数据，但内容不一致，优先看这里。",
    KIND_ONLY_A: "A 有数据，B 对应区域为空。",
    KIND_ONLY_B: "B 有数据，A 对应区域为空。",
    KIND_RAW: "细粒度差异区，用于定位具体字节。",
}


@dataclass
class Row:
    kind: str
    start: int
    end: int
    length: int
    blocks: int
    non_ff_a: int
    non_ff_b: int
    diff_bytes: int
    summary_a: str
    summary_b: str

    @property
    def note(self) -> str:
        return EXPLAIN.get(self.kind, "")


@dataclass
class Result:
    size_a: int
    size_b: int
    non_ff_a: int
    non_ff_b: int
    block_size: int
    diff_bytes: int
    rows: list = field(default_factory=list)

    @property
    def identical(self) -> bool:
        return self.size_a == self.size_b and self.diff_bytes == 0


def _xor(a: bytes, b: bytes) -> bytes:
    """两段等长数据的异或；较短的一段视为缺失（按不同计）。"""
    n = max(len(a), len(b))
    x = (int.from_bytes(a.ljust(n, b"\0"), "little") ^ int.from_bytes(b.ljust(n, b"\0"), "little"))
    return x.to_bytes(n, "little")


def _count_diff(a: bytes, b: bytes) -> int:
    common = min(len(a), len(b))
    if a[:common] == b[:common]:
        return max(len(a), len(b)) - common
    x = _xor(a[:common], b[:common])
    return common - x.count(0) + max(len(a), len(b)) - common


def _summary(data: bytes, start: int, length: int) -> str:
    if start >= len(data):
        return "无数据"
    part = data[start:start + length]
    return f"CRC32=0x{crc32(part):08X}; 前16={' '.join(f'{b:02X}' for b in part[:16])}"


def _classify(non_a: int, non_b: int, diff: int) -> str:
    if non_a == 0 and non_b == 0:
        return KIND_BLANK
    if non_a and not non_b:
        return KIND_ONLY_A
    if non_b and not non_a:
        return KIND_ONLY_B
    return KIND_SAME if diff == 0 else KIND_DIFF


def analyze(a: bytes, b: bytes, block_size: int = 64 * 1024, merge_gap: int = 256,
            hide_blank: bool = True, include_raw: bool = False) -> Result:
    size = max(len(a), len(b))
    rows: list = []
    current: Row | None = None
    total_diff = 0
    for start in range(0, size, block_size):
        length = min(block_size, size - start)
        pa, pb = a[start:start + length], b[start:start + length]
        non_a = len(pa) - pa.count(0xFF)
        non_b = len(pb) - pb.count(0xFF)
        diff = _count_diff(pa, pb)
        total_diff += diff
        kind = _classify(non_a, non_b, diff)
        if hide_blank and kind == KIND_BLANK:
            if current:
                rows.append(current)
                current = None
            continue
        if current and current.kind == kind:
            current.end = start + length - 1
            current.length += length
            current.blocks += 1
            current.non_ff_a += non_a
            current.non_ff_b += non_b
            current.diff_bytes += diff
        else:
            if current:
                rows.append(current)
            current = Row(kind, start, start + length - 1, length, 1, non_a, non_b, diff, "", "")
    if current:
        rows.append(current)
    if include_raw:
        rows.extend(diff_ranges(a, b, merge_gap))
    rows.sort(key=lambda r: (r.start, r.kind))
    for r in rows:
        span = min(r.length, 64 * 1024) if r.kind == KIND_RAW else r.length
        r.summary_a = _summary(a, r.start, span)
        r.summary_b = _summary(b, r.start, span)
    return Result(len(a), len(b), len(a) - a.count(0xFF), len(b) - b.count(0xFF), block_size, total_diff, rows)


def diff_ranges(a: bytes, b: bytes, merge_gap: int = 256, limit: int = 5000) -> list:
    """逐字节差异区间；间隔不超过 merge_gap 的相邻差异合并成一段。"""
    common = min(len(a), len(b))
    size = max(len(a), len(b))
    runs = []
    if a[:common] != b[:common]:
        x = _xor(a[:common], b[:common])
        runs = [(m.start(), m.end() - 1, m.end() - m.start() - m.group().count(0))
                for m in re.finditer(rb"[^\x00](?:[\x00]{0,%d}[^\x00])*" % merge_gap, x, re.S)]
    if size > common:
        if runs and common - runs[-1][1] - 1 <= merge_gap:
            s, _e, d = runs.pop()
            runs.append((s, size - 1, d + size - common))
        else:
            runs.append((common, size - 1, size - common))
    rows = []
    for s, e, d in runs[:limit]:
        pa, pb = a[s:e + 1], b[s:e + 1]
        rows.append(Row(KIND_RAW, s, e, e - s + 1, 0, len(pa) - pa.count(0xFF), len(pb) - pb.count(0xFF),
                        d, "", ""))
    return rows


def byte_diff_ranges(a: bytes, b: bytes) -> list:
    """逐字节差异，连续的不同字节合并成闭区间 (start, end)。一边更长的尾部也算差异。"""
    ranges: list = []
    start = None
    last = -2
    common = min(len(a), len(b))
    step = 65536

    def mark(pos: int) -> None:
        nonlocal start, last
        if start is None or pos != last + 1:
            if start is not None:
                ranges.append((start, last))
            start = pos
        last = pos

    base = 0
    while base < common:
        end = min(base + step, common)
        if a[base:end] != b[base:end]:
            left, right = a[base:end], b[base:end]
            for i in range(end - base):
                if left[i] != right[i]:
                    mark(base + i)
        base = end
    if len(a) != len(b):
        tail = common
        end = max(len(a), len(b)) - 1
        if start is not None and last + 1 == tail:
            last = end
        else:
            if start is not None:
                ranges.append((start, last))
            start, last = tail, end
    if start is not None:
        ranges.append((start, last))
    return ranges


def to_csv(result: Result) -> str:
    out = io.StringIO()
    w = csv.writer(out, lineterminator="\r\n")
    w.writerow(["结论", "开始", "结束", "长度", "块数", "A非FF", "B非FF", "差异字节", "A摘要", "B摘要", "说明"])
    for r in result.rows:
        w.writerow([r.kind, f"0x{r.start:08X}", f"0x{r.end:08X}", r.length, r.blocks, r.non_ff_a,
                    r.non_ff_b, r.diff_bytes, r.summary_a, r.summary_b, r.note])
    return out.getvalue()
