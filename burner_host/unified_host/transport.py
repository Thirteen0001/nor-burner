"""USB 虚拟串口的发现与收发。

烧录器固件枚举为 STM32 Virtual ComPort（VID 0x0483 / PID 0x5740）。
主板 COM1 与 FTDI 调试口（VID 0x0403）永远不会被选用。
"""
from __future__ import annotations

from dataclasses import dataclass

STM_VID = 0x0483
STM_CDC_PID = 0x5740
FTDI_VID = 0x0403
BAUD = 115200

KIND_BURNER = "burner"      # 0483:5740，烧录器
KIND_OTHER = "other"        # 其他串口，仅在用户要求时显示
KIND_FORBIDDEN = "forbidden"  # COM1 / FTDI，永不使用


@dataclass
class PortInfo:
    device: str
    description: str
    kind: str
    reason: str = ""

    @property
    def label(self) -> str:
        return f"{self.device}  {self.description}".strip()


def classify_port(device: str, vid, pid, description: str = "", hwid: str = "") -> tuple:
    """返回 (kind, reason)。纯函数，便于测试。"""
    name = (device or "").upper().rstrip(":")
    text = f"{description} {hwid}".upper()
    if name == "COM1":
        return KIND_FORBIDDEN, "主板 COM1"
    if vid == FTDI_VID or "VID_0403" in text or "0403:6001" in text or "FTDI" in text:
        return KIND_FORBIDDEN, "FTDI 调试口"
    if vid == STM_VID and pid == STM_CDC_PID:
        return KIND_BURNER, ""
    if vid is None and "VID_0483&PID_5740" in text:
        return KIND_BURNER, ""
    return KIND_OTHER, ""


def list_ports(include_other: bool = False) -> list:
    from serial.tools import list_ports as lp

    found = []
    for p in lp.comports():
        kind, reason = classify_port(p.device, getattr(p, "vid", None), getattr(p, "pid", None),
                                     p.description or "", p.hwid or "")
        if kind == KIND_BURNER or (kind == KIND_OTHER and include_other):
            found.append(PortInfo(p.device, p.description or "", kind, reason))
    found.sort(key=lambda i: (i.kind != KIND_BURNER, i.device))
    return found


def check_port_allowed(device: str) -> None:
    """用户手动输入端口名时的最后一道检查。"""
    from serial.tools import list_ports as lp

    kind, reason = classify_port(device, None, None)
    for p in lp.comports():
        if (p.device or "").upper() == (device or "").upper():
            kind, reason = classify_port(p.device, getattr(p, "vid", None), getattr(p, "pid", None),
                                         p.description or "", p.hwid or "")
            break
    if kind == KIND_FORBIDDEN:
        raise PermissionError(f"{device} 是{reason}，不能用作烧录器端口。请连接 STM32 核心板的 USB 口。")


class Transport:
    name = ""

    def write(self, data: bytes) -> None:
        raise NotImplementedError

    def read(self, timeout: float) -> bytes:
        """返回当前可读的字节；timeout 内无数据则返回 b""。"""
        raise NotImplementedError

    def close(self) -> None:
        pass


class SerialTransport(Transport):
    def __init__(self, device: str) -> None:
        import serial

        check_port_allowed(device)
        self.name = device
        self._ser = serial.Serial(device, BAUD, timeout=0.05, write_timeout=5, dsrdtr=False, rtscts=False)
        try:
            # 固件用 DTR 判断上位机是否在线；掉线时固件自动回安全态
            self._ser.dtr = True
            self._ser.rts = False
        except Exception:
            pass

    def write(self, data: bytes) -> None:
        self._ser.write(data)
        self._ser.flush()

    def read(self, timeout: float) -> bytes:
        self._ser.timeout = max(0.0, timeout)
        data = self._ser.read(1)
        if data:
            waiting = self._ser.in_waiting
            if waiting:
                data += self._ser.read(waiting)
        return data

    def close(self) -> None:
        try:
            self._ser.close()
        except Exception:
            pass
