"""用真正的上位机代码驱动 firmware_ref 的 C 实现（编译成 PC 程序，经管道通信）。

目的是证明 C 参考实现与上位机对协议的理解一致。没有 gcc 时跳过。
"""
import os
import queue
import shutil
import subprocess
import threading

import pytest

from unified_host import flows
from unified_host import protocol as P
from unified_host.client import BurnerClient, DeviceError
from unified_host.transport import Transport

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REF = os.path.join(ROOT, "firmware_ref")
CC = shutil.which("gcc") or shutil.which("cc")

pytestmark = pytest.mark.skipif(CC is None, reason="没有 C 编译器")


class PipeTransport(Transport):
    name = "firmware_ref mock"

    def __init__(self, exe: str, env: dict) -> None:
        self.proc = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0,
                                     env={**os.environ, **env})
        self._q: queue.Queue = queue.Queue()
        threading.Thread(target=self._pump, daemon=True).start()

    def _pump(self) -> None:
        while True:
            data = self.proc.stdout.read(65536)
            if not data:
                return
            self._q.put(data)

    def write(self, data: bytes) -> None:
        self.proc.stdin.write(data)
        self.proc.stdin.flush()

    def read(self, timeout: float) -> bytes:
        try:
            data = self._q.get(timeout=max(timeout, 0.001))
        except queue.Empty:
            return b""
        while not self._q.empty():
            data += self._q.get_nowait()
        return data

    def close(self) -> None:
        try:
            self.proc.stdin.close()
            self.proc.wait(timeout=5)
        except Exception:
            self.proc.kill()


@pytest.fixture(scope="module")
def exe(tmp_path_factory):
    out = str(tmp_path_factory.mktemp("fw") / "bp_mock")
    subprocess.run(
        [CC, "-std=c99", "-Wall", "-Wextra", "-Werror", "-O2", "-o", out,
         os.path.join(REF, "bp_proto.c"), os.path.join(REF, "bp_device.c"),
         os.path.join(REF, "host_test", "mock_main.c")],
        check=True,
    )
    return out


@pytest.fixture
def fw(exe):
    opened = []

    def start(**env):
        texts = []
        client = BurnerClient(PipeTransport(exe, {k: str(v) for k, v in env.items()}), on_text=texts.append)
        client.connect()
        client.texts = texts
        opened.append(client)
        return client

    yield start
    for client in opened:
        client.close()


def test_hello_board_and_chip_descriptors(fw):
    client = fw()
    assert client.mode == "binary"
    assert client.info.slot_count == 5 and client.info.max_payload == P.MAX_PAYLOAD
    for cap in (P.CAP_BOARD, P.CAP_CHIP_READ, P.CAP_CHIP_ERASE, P.CAP_CHIP_WRITE, P.CAP_PIN_DIAG):
        assert client.supports(cap)
    board = client.board_info()
    assert board.valid and board.board_id == 0x0003
    assert client.eeprom_read(0, 16) == bytes.fromhex("42524431000301000000000000002FB8")
    chips = client.chips()
    assert [c.ready for c in chips] == [True, True, False, False, False]
    assert chips[0].name == "MOCK-NOR1M" and chips[0].id_text == "C2 7E 0C 01"
    assert chips[1].name == "W25Q256" and chips[1].chip_id == b"\xEF\x40\x19"
    assert chips[1].capacity == 32 * 1024 * 1024 and chips[1].addr_bytes == 4


def test_complete_read_matches_device_crc(fw, tmp_path):
    client = fw(MOCK_CHATTER=1)  # 调试打印夹在帧之间也不能影响数据
    chip = client.chip_info(1)
    result = flows.read_to_file(client, chip, str(tmp_path / "nor.bin"))
    data = (tmp_path / "nor.bin").read_bytes()
    assert len(data) == chip.capacity == result.length
    assert P.crc32(data) == client.crc(1, 0, chip.capacity)
    assert data[chip.capacity // 2:] == b"\xFF" * (chip.capacity // 2)
    assert any("status" in line for line in client.texts)


def test_w25q256_upper_half_is_not_a_mirror(fw):
    client = fw()
    low = client.read(2, 0, 4096)
    high = client.read(2, 0x1000000, 4096)
    assert low == bytes(i & 0xFF for i in range(4096))
    assert high == bytes((i * 7 + 1) & 0xFF for i in range(4096))
    assert client.read(2, 32 * 1024 * 1024 - 16, 16) == b"\xFF" * 16
    with pytest.raises(DeviceError) as err:
        client.read(2, 32 * 1024 * 1024 - 8, 16)
    assert err.value.status == P.Status.OUT_OF_RANGE


def test_write_with_and_without_erase(fw, tmp_path):
    client = fw()
    chip = client.chip_info(1)
    original = flows.read_range(client, chip, 0, chip.capacity)[0]

    image = bytes((i * 31 + 7) & 0xFF for i in range(200_000))
    plan = flows.plan_write(chip, image, 0, True, True, True, None)
    result = flows.write(client, chip, plan)
    assert result.verified
    after = flows.read_range(client, chip, 0, chip.capacity)[0]
    assert after[:len(image)] == image
    # 只擦除了文件覆盖到的块，后面的内容原样保留
    edge = -(-len(image) // chip.erase_block) * chip.erase_block
    assert after[edge:] == original[edge:]

    # 不擦除：只清位的改动可以直接写
    patched = bytearray(image)
    patched[100] &= 0x0F
    flows.write(client, chip, flows.plan_write(chip, bytes(patched), 0, False, True, False, None))
    assert flows.read_range(client, chip, 0, len(patched))[0] == bytes(patched)

    # 不擦除且需要把 0 变回 1：上位机在动芯片之前就拒绝
    with pytest.raises(flows.FlowError):
        flows.write(client, chip, flows.plan_write(chip, image, 0, False, True, False, None))
    assert flows.read_range(client, chip, 0, len(patched))[0] == bytes(patched)


def test_device_itself_refuses_unprogrammable_data(fw):
    client = fw()
    data = b"\xFF" * 256
    client.write_begin(1, 0, len(data), P.crc32(data))
    with pytest.raises(DeviceError) as err:
        client.write_data(1, 0, data)
    assert err.value.status == P.Status.NEEDS_ERASE
    with pytest.raises(DeviceError) as err:
        client.write_data(1, 0, data)
    assert err.value.status == P.Status.BAD_STATE


def test_retransmitted_block_is_not_programmed_twice(fw):
    client = fw()
    client.erase_range(1, 0, 4096)
    first, second = b"\x12\x34" * 128, b"\x56\x78" * 128
    client.write_begin(1, 0, 512, P.crc32(first + second))
    ack = client.write_data(1, 0, first)
    assert client.write_data(1, 0, first) == ack == (256, P.crc32(first))
    client.write_data(1, 256, second)
    assert client.write_end(1) == (512, P.crc32(first + second))
    assert client.read(1, 0, 512) == first + second


def test_erase_needs_unlock_word_and_can_be_aborted(fw):
    client = fw(MOCK_ERASE_US=20000)
    with pytest.raises(DeviceError) as err:
        client._request(P.Cmd.CHIP_ERASE_ALL, bytes([1, 0, 0, 0, 0, 0, 0, 0]))
    assert err.value.status == P.Status.LOCKED
    assert client.read(1, 0, 16) != b"\xFF" * 16

    client.pin_hold(3)
    assert client.pin_stat().manual
    seen, cancel = [], threading.Event()

    def progress(p):
        seen.append(p.done)
        if len(seen) >= 3:
            cancel.set()   # 擦到一半时取消：上位机在长操作中途发 ABORT

    with pytest.raises(flows.Cancelled):
        flows.erase(client, client.chip_info(1), 0, 1024 * 1024, progress=progress, cancel=cancel)
    assert 0 < seen[-1] < 1024 * 1024
    status = client.pin_stat()
    assert not status.manual and all(p.idr == "1" for p in status.pins)
    assert client.ping() is None


def test_pin_rules_and_eeprom_guard(fw):
    client = fw()
    client.pin_hold(2)
    levels = {p.net: p.idr for p in client.pin_stat().pins}
    assert levels["CE2"] == "0" and levels["CE1"] == "1" and levels["WE"] == "1"
    with pytest.raises(DeviceError) as err:
        client.pin_set("WE", False)
    assert err.value.status == P.Status.BAD_STATE
    with pytest.raises(DeviceError) as err:
        client.pin_set("WP", False)
    assert err.value.status == P.Status.WP_HARDWARE
    client.pin_safe()
    assert all(p.idr == "1" for p in client.pin_stat().pins)

    # 没有解锁字的 EEPROM 写入被固件拒绝，内容不变
    with pytest.raises(DeviceError) as err:
        client._request(P.Cmd.EEPROM_WRITE, bytes(4) + bytes([0, 0, 16, 0]) + bytes(16))
    assert err.value.status == P.Status.LOCKED
    assert client.board_info().board_id == 0x0003


def test_garbage_and_bad_crc_do_not_break_the_stream(fw):
    client = fw()
    client.transport.write(b"\xA5\x5A\x01 half a header then text\r\n\xA5")
    frame = bytearray(P.request(P.Cmd.PING, 77, b"abcd"))
    frame[-1] ^= 0xFF
    client.transport.write(bytes(frame))
    seen = []
    for _ in range(20):
        seen += [i for i in client._read_items(0.2) if i[0] == "frame"]
        if seen:
            break
    assert seen and seen[0][1].status == P.Status.BAD_CRC and seen[0][1].seq == 77
    assert client._request(P.Cmd.PING, b"hello") == b"hello"
