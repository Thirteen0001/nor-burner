"""应用上下文：连接状态、后台任务、日志。所有页面通过它访问设备。"""
from __future__ import annotations

import threading
import time

from PySide6.QtCore import QObject, QThread, QTimer, Signal

from .. import boards, flows
from .. import protocol as P
from ..client import MODE_TEXT, BurnerClient, DeviceError, LinkError
from ..progress import Progress, ProgressTracker
from ..settings import Settings


class Worker(QThread):
    """在后台线程里跑一个函数。函数拿到 worker 自身，用它报告进度、写日志、检查取消。"""

    progress = Signal(object)
    message = Signal(str, str)
    succeeded = Signal(object)
    failed = Signal(object)

    def __init__(self, fn, parent=None) -> None:
        super().__init__(parent)
        self._fn = fn
        self.cancel = threading.Event()
        self._last_emit = 0.0
        self._last_key = None

    def report(self, p: Progress) -> None:
        now = time.monotonic()
        key = (p.step, p.phase)
        # 节流：界面每秒刷新约 20 次就够了；阶段切换和收尾一定要送达
        if key == self._last_key and p.done < p.total and now - self._last_emit < 0.05:
            return
        self._last_key = key
        self._last_emit = now
        self.progress.emit(p)

    def log(self, text: str, level: str = "info") -> None:
        self.message.emit(level, text)

    def run(self) -> None:
        try:
            result = self._fn(self)
        except BaseException as exc:  # noqa: BLE001 - 需要把任何失败带回界面线程
            self.failed.emit(exc)
        else:
            self.succeeded.emit(result)


def describe_error(exc: BaseException) -> str:
    if isinstance(exc, flows.Cancelled):
        return "已取消"
    if isinstance(exc, (flows.FlowError, DeviceError, LinkError, PermissionError)):
        return str(exc)
    if isinstance(exc, OSError):
        return f"文件或端口错误：{exc}"
    return f"{type(exc).__name__}: {exc}"


class AppContext(QObject):
    connection_changed = Signal()
    busy_changed = Signal(bool)
    log_message = Signal(str, str)          # level, text
    task_started = Signal(str)
    task_progress = Signal(object)          # Snapshot
    task_finished = Signal(str, str, str)   # title, state(ok/warn/error), text
    open_in_editor = Signal(str, int)       # path, offset
    use_as_input = Signal(str)              # 把文件送到烧录页作为写入文件
    navigate = Signal(str)                  # 页面 key
    theme_changed = Signal(str)
    _device_text = Signal(str)

    def __init__(self, settings: Settings | None = None) -> None:
        super().__init__()
        self.settings = settings or Settings()
        self.window = None
        self.client: BurnerClient | None = None
        self.info: P.DeviceInfo | None = None
        self.board: P.BoardInfo | None = None
        self.profile: boards.BoardProfile | None = None
        self.chips: list = []
        self.busy = False
        self.target: tuple | None = None
        self.pin_manual = False
        self._worker: Worker | None = None
        self._ping_failures = 0
        self._pinging = False
        self._device_text.connect(self._on_device_text)
        self._timer = QTimer(self)
        self._timer.setInterval(1500)
        self._timer.timeout.connect(self._keepalive)
        self._timer.start()

    # ------------------------------------------------------------ 状态

    @property
    def connected(self) -> bool:
        return self.client is not None

    @property
    def legacy(self) -> bool:
        return self.client is not None and self.client.mode == MODE_TEXT

    def supports(self, cap: int) -> bool:
        return self.client is not None and self.client.supports(cap)

    @property
    def board_text(self) -> str:
        if self.board is None or not self.board.present:
            if any(c.ready for c in self.chips):
                return "芯片已识别，板 ID 未读到"
            return "未检测到扩展板"
        if self.board.blank:
            return "EEPROM 未写入板 ID"
        if not self.board.valid:
            return "板 ID 无效"
        return f"{self.profile.name}（{self.board.board_id:04X}）"

    def log(self, text: str, level: str = "info") -> None:
        self.log_message.emit(level, text)

    def _on_device_text(self, line: str) -> None:
        if not line.startswith("[usb] status"):
            self.log_message.emit("device", line)
        client = self.client
        if client is None or client.mode != MODE_TEXT or self.busy:
            return
        if not client.apply_identification_from(line):
            return
        board, chips = client.text_board, list(client.text_chips)
        self.board = board
        self.profile = boards.lookup(board.board_id) if board and board.valid else None
        self.chips = chips
        self.connection_changed.emit()

    # ------------------------------------------------------------ 连接

    def connect_to(self, kind: str, target: str) -> None:
        """kind: "serial"（target 为端口名）或 "sim"（target 为模拟场景）。"""
        if self.busy or self.connected:
            return

        def job(task):
            if kind == "sim":
                from ..sim.device import SimDevice, SimTransport

                transport = SimTransport(SimDevice(target, speed=1.5 * 1024 * 1024))
            else:
                from ..transport import SerialTransport

                transport = SerialTransport(target)
            client = BurnerClient(transport, on_text=self._device_text.emit)
            try:
                client.connect()
                return client, self._load_device(client)
            except BaseException:
                transport.close()
                raise

        def done(result):
            self.client, (self.board, self.profile, self.chips) = result
            self.info = self.client.info
            self.target = (kind, target)
            self._ping_failures = 0
            self.pin_manual = False
            if self.legacy:
                self.log(f"已连接 {self.client.transport.name}：扩展板 {self.board_text}。"
                         "这台固件可以识别扩展板和芯片，还不能读取、写入或擦除。", "warn")
            else:
                self.log(f"已连接 {self.client.transport.name}：{self.info.name}，固件 {self.info.fw_version}，"
                         f"协议 {self.info.proto_major}.{self.info.proto_minor}，扩展板：{self.board_text}")
            self.connection_changed.emit()

        self.run_task("连接", job, on_done=done, quiet=True)

    @staticmethod
    def _load_device(client: BurnerClient) -> tuple:
        if client.mode == MODE_TEXT:
            if not client._probe_cached:
                client.probe_text()
            board, chips = client.text_board, list(client.text_chips)
            client._probe_cached = False
            profile = boards.lookup(board.board_id) if board and board.valid else None
            return board, profile, chips
        board = client.board_info() if client.supports(P.CAP_BOARD) else None
        profile = boards.lookup(board.board_id) if board and board.valid else None
        chips = client.chips() if client.supports(P.CAP_CHIP_READ) else []
        return board, profile, chips

    def refresh_device(self, on_done=None) -> None:
        if not self.connected:
            return

        def done(result):
            self.board, self.profile, self.chips = result
            self.log(f"已刷新：扩展板 {self.board_text}，"
                     f"{sum(1 for c in self.chips if c.ready)}/{len(self.chips)} 个槽位有芯片")
            self.connection_changed.emit()
            if on_done:
                on_done()

        self.run_task("刷新设备", lambda task: self._load_device(self.client), on_done=done, quiet=True)

    def disconnect_device(self, reason: str = "") -> None:
        client = self.client
        if client is None:
            return
        self.client = None
        self.info = self.board = self.profile = None
        self.chips = []
        self.pin_manual = False
        client.close(safe=not reason)  # 正常断开前先回安全态；链路已断就不必再发
        self.log(reason or "已断开连接（断开前已发送 SAFE，引脚回到安全态）", "warn" if reason else "info")
        self.connection_changed.emit()

    def _keepalive(self) -> None:
        client = self.client
        if client is None or self.busy or self._pinging:
            return
        self._pinging = True

        def ping():
            try:
                client.ping()
                self._ping_failures = 0
            except (LinkError, DeviceError, OSError):
                self._ping_failures += 1
            finally:
                self._pinging = False

        threading.Thread(target=ping, daemon=True).start()
        if self._ping_failures >= 2 and self.client is client:
            self.disconnect_device("连接已断开：设备不再应答（USB 被拔出或固件复位）。")

    # ------------------------------------------------------------ 后台任务

    def run_task(self, title: str, fn, on_done=None, on_error=None, quiet: bool = False) -> bool:
        """在后台执行 fn(task)。同一时间只允许一个任务。quiet 的任务不占用进度区。"""
        if self.busy:
            self.log(f"正在执行其他操作，「{title}」未开始。", "warn")
            return False
        worker = Worker(fn, self)
        tracker = ProgressTracker()
        self._worker = worker
        worker.message.connect(lambda level, text: self.log_message.emit(level, text))
        if not quiet:
            worker.progress.connect(lambda p: self.task_progress.emit(tracker.update(p)))

        def release() -> None:
            # 先释放占用，回调里才能接着发起下一个任务（例如写完后刷新槽位）
            self._worker = None
            self.busy = False
            self.busy_changed.emit(False)
            worker.deleteLater()

        def announce(state: str, text: str) -> None:
            if not quiet:
                self.task_finished.emit(title, state, text)

        def succeeded(result) -> None:
            release()
            out = on_done(result) if on_done else ""
            # 回调可返回结果文字，或 (状态, 文字) 表示「任务跑完了但结论不好」
            if isinstance(out, tuple):
                announce(*out)
            else:
                announce("ok", out or "")

        def failed(exc) -> None:
            text = describe_error(exc)
            cancelled = isinstance(exc, flows.Cancelled)
            self.log(f"{title}已取消" if cancelled else f"{title}失败：{text}", "warn" if cancelled else "error")
            release()
            announce("warn" if cancelled else "error", f"{title}已取消。" if cancelled else f"{title}失败：{text}")
            if on_error:
                on_error(exc)
            elif not cancelled and self.window is not None:
                from .widgets import message

                message(self.window, f"{title}失败", text, "error")

        worker.succeeded.connect(succeeded)
        worker.failed.connect(failed)
        self.busy = True
        self.busy_changed.emit(True)
        if not quiet:
            self.task_started.emit(title)
        worker.start()
        return True

    def cancel_task(self) -> None:
        if self._worker is not None:
            self._worker.cancel.set()
            self.log("已请求取消，等待设备停在安全位置…", "warn")

    def wait_idle(self, timeout_ms: int = 8000) -> None:
        if self._worker is not None:
            self._worker.wait(timeout_ms)

    def set_theme(self, theme: str) -> None:
        self.settings.set("theme", theme)
        self.theme_changed.emit(theme)
