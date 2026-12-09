"""板型描述的数据结构，以及烧录器主机侧的总线引脚表。"""
from __future__ import annotations

from dataclasses import dataclass, field

# (网络名, MCU 引脚, 分组)。来源：新版 iqr_pin_tool 的 PIN_MAP，与固件 iqr_pin 表一致。
HOST_BUS_PINS = [
    ("CE1", "PG6", "ce"), ("CE2", "PG7", "ce"), ("CE3", "PG8", "ce"),
    ("CE4", "PG9", "ce"), ("CE5", "PG10", "ce"),
    ("RESET", "PG11", "ctl"), ("OE", "PD4", "ctl"), ("WE", "PD5", "ctl"),
    ("A0", "PF0", "addr"), ("A1", "PF1", "addr"), ("A2", "PF2", "addr"), ("A3", "PF3", "addr"),
    ("A4", "PF4", "addr"), ("A5", "PF5", "addr"), ("A6", "PF12", "addr"), ("A7", "PF13", "addr"),
    ("A8", "PF14", "addr"), ("A9", "PF15", "addr"), ("A10", "PG0", "addr"), ("A11", "PG1", "addr"),
    ("A12", "PG2", "addr"), ("A13", "PG3", "addr"), ("A14", "PG4", "addr"), ("A15", "PG5", "addr"),
    ("A16", "PG12", "addr"), ("A17", "PC0", "addr"), ("A18", "PC1", "addr"), ("A19", "PE3", "addr"),
    ("A20", "PE4", "addr"), ("A21", "PE5", "addr"), ("A22", "PE6", "addr"),
    ("DQ0", "PD14", "dq"), ("DQ1", "PD15", "dq"), ("DQ2", "PD0", "dq"), ("DQ3", "PD1", "dq"),
    ("DQ4", "PE7", "dq"), ("DQ5", "PE8", "dq"), ("DQ6", "PE9", "dq"), ("DQ7", "PE10", "dq"),
    ("DQ8", "PE11", "dq"), ("DQ9", "PE12", "dq"), ("DQ10", "PE13", "dq"), ("DQ11", "PE14", "dq"),
    ("DQ12", "PE15", "dq"), ("DQ13", "PD8", "dq"), ("DQ14", "PD9", "dq"), ("DQ15", "PD10", "dq"),
]

PIN_GROUPS = [
    ("ce", "片选 CE1–CE5（低有效）"),
    ("ctl", "控制线 RESET# / OE# / WE#"),
    ("addr", "地址线 A0–A22"),
    ("dq", "数据线 DQ0–DQ15"),
]

SAFETY_NOTES = [
    "WP# 在原理图上直接接 VIO，不是软件脚；PG8 是 CE3，不是 WP。",
    "安全态：全部 CE 拉高，RESET# / OE# / WE# 拉高。断线或 5 秒无通信时固件会自动回到安全态。",
    "任意 CE 为低时固件禁止拉低 WE#，以免误写 Flash。",
    "只读识别只发 CFI/ID 读取，不擦除、不编程、不解锁。",
]


@dataclass
class BoardProfile:
    """一种扩展板。新增板型见 docs/extending.md。"""

    board_id: int
    name: str
    summary: str = ""
    pin_map: list = field(default_factory=lambda: list(HOST_BUS_PINS))
    notes: list = field(default_factory=list)
    #: 该板专用页面：[(导航标题, 工厂函数(app_context) -> Page)]
    extra_pages: list = field(default_factory=list)

    @property
    def id_text(self) -> str:
        return f"{self.board_id:04X}"
