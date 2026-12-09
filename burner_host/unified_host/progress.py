"""进度计算：百分比、速度、剩余时间。不依赖界面，可单独测试。"""
from __future__ import annotations

import time
from dataclasses import dataclass


@dataclass
class Progress:
    phase: str            # 阶段名：读取 / 擦除 / 写入 / 校验 ...
    done: int
    total: int
    address: int = 0
    step: int = 1         # 第几个阶段（从 1 起）
    steps: int = 1        # 一共几个阶段
    unit: str = "B"       # "B" 表示字节


@dataclass
class Snapshot:
    phase: str
    step: int
    steps: int
    percent: float
    overall: float
    done: int
    total: int
    address: int
    speed: float          # 字节/秒
    eta: float | None     # 秒；未知为 None
    elapsed: float

    @property
    def percent_text(self) -> str:
        return f"{self.percent:.1f}%"

    @property
    def overall_text(self) -> str:
        return f"{self.overall:.1f}%"

    @property
    def speed_text(self) -> str:
        return format_speed(self.speed)

    @property
    def eta_text(self) -> str:
        return format_duration(self.eta)

    @property
    def amount_text(self) -> str:
        return f"{format_bytes(self.done)} / {format_bytes(self.total)}"


def format_bytes(n: float) -> str:
    if n >= 1024 * 1024:
        return f"{n / (1024 * 1024):.2f} MB"
    if n >= 1024:
        return f"{n / 1024:.1f} KB"
    return f"{int(n)} B"


def format_speed(bps: float) -> str:
    if bps <= 0:
        return "-- KB/s"
    if bps >= 1024 * 1024:
        return f"{bps / (1024 * 1024):.2f} MB/s"
    if bps >= 1024:
        return f"{bps / 1024:.1f} KB/s"
    return f"{bps:.0f} B/s"


def format_duration(seconds: float | None) -> str:
    if seconds is None:
        return "--:--"
    s = int(round(seconds))
    if s >= 3600:
        return f"{s // 3600}:{s % 3600 // 60:02d}:{s % 60:02d}"
    return f"{s // 60:02d}:{s % 60:02d}"


class ProgressTracker:
    """每个阶段单独计速度；总进度按阶段数平均分配。"""

    def __init__(self, clock=time.monotonic) -> None:
        self._clock = clock
        self._start = clock()
        self._phase_key = None
        self._phase_start = self._start
        self._phase_base = 0

    def update(self, p: Progress) -> Snapshot:
        now = self._clock()
        key = (p.step, p.phase)
        if key != self._phase_key:
            self._phase_key = key
            self._phase_start = now
            self._phase_base = p.done
        total = max(p.total, 0)
        done = min(max(p.done, 0), total) if total else 0
        percent = 100.0 * done / total if total else 0.0
        elapsed = now - self._phase_start
        moved = done - self._phase_base
        speed = moved / elapsed if elapsed > 0.05 and moved > 0 else 0.0
        if total and done >= total:
            eta: float | None = 0.0
        elif speed > 0:
            eta = (total - done) / speed
        else:
            eta = None
        steps = max(p.steps, 1)
        overall = 100.0 * ((p.step - 1) + (done / total if total else 0.0)) / steps
        return Snapshot(p.phase, p.step, steps, percent, min(overall, 100.0), done, total, p.address,
                        speed, eta, now - self._start)
