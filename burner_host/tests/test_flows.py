import os
import threading

import pytest

from conftest import make_client
from unified_host import compare, flows, integrity
from unified_host import protocol as P
from unified_host.client import MODE_TEXT, BurnerClient, DeviceError, parse_text_probe
from unified_host.progress import Progress, ProgressTracker


def test_full_read_is_complete(small, tmp_path):
    client, device, chip = small
    seen = []
    out = tmp_path / "dump.bin"
    result = flows.read_to_file(client, chip, str(out), progress=seen.append)
    assert result.length == chip.capacity == out.stat().st_size
    assert out.read_bytes() == bytes(device.chips[4].mem)
    assert result.crc32 == P.crc32(bytes(device.chips[4].mem))
    assert seen[0].done == 0 and seen[-1].done == seen[-1].total == chip.capacity
    assert not os.path.exists(str(out) + ".part")


def test_read_survives_dropped_and_corrupted_frames(small, tmp_path):
    client, device, chip = small
    device.chatter = True
    device.drop_next = 1
    data, _ = flows.read_range(client, chip, 0, 16384)
    device.corrupt_next = 1
    data2, _ = flows.read_range(client, chip, 0, 16384)
    assert data == data2 == bytes(device.chips[4].mem[:16384])


def test_cancelled_read_leaves_no_file(small, tmp_path):
    client, _device, chip = small
    cancel = threading.Event()
    out = tmp_path / "dump.bin"

    def progress(p):
        if p.done >= 64 * 1024:
            cancel.set()

    with pytest.raises(flows.Cancelled):
        flows.read_to_file(client, chip, str(out), progress=progress, cancel=cancel)
    assert not out.exists() and not os.path.exists(str(out) + ".part")


def test_write_with_erase_and_verify(small, tmp_path):
    client, device, chip = small
    data = os.urandom(200 * 1024)
    plan = flows.plan_write(chip, data, 0, erase_first=True, verify=True, backup_path=str(tmp_path / "bak.bin"))
    assert plan.phases == ["备份", "擦除", "写入", "校验"]
    assert plan.erase_length == 256 * 1024  # 向 64KB 块取整
    before = bytes(device.chips[4].mem[:plan.erase_length])
    phases = []
    result = flows.write(client, chip, plan, progress=lambda p: phases.append(p.phase))
    assert result.verified and result.crc32 == P.crc32(data)
    mem = device.chips[4].mem
    assert bytes(mem[:len(data)]) == data
    assert bytes(mem[len(data):plan.erase_length]) == b"\xFF" * (plan.erase_length - len(data))
    assert (tmp_path / "bak.bin").read_bytes() == before
    assert [p for i, p in enumerate(phases) if i == 0 or phases[i - 1] != p] == plan.phases


def test_write_without_erase_is_allowed_on_blank_area(small):
    client, device, chip = small
    start = 768 * 1024  # 模拟芯片后半部分是空白
    data = os.urandom(4096 * 3)
    plan = flows.plan_write(chip, data, start, erase_first=False, verify=True)
    assert plan.phases == ["可写性检查", "写入", "校验"]
    flows.write(client, chip, plan)
    assert bytes(device.chips[4].mem[start:start + len(data)]) == data
    assert P.Cmd.CHIP_ERASE_RANGE not in device.log


def test_write_without_erase_refuses_before_touching_chip(small):
    client, device, chip = small
    before = bytes(device.chips[4].mem)
    plan = flows.plan_write(chip, b"\xFF" * 8192, 0, erase_first=False, verify=True)
    with pytest.raises(flows.FlowError, match="需要先擦除"):
        flows.write(client, chip, plan)
    assert bytes(device.chips[4].mem) == before
    assert P.Cmd.CHIP_WRITE_DATA not in device.log


def test_file_size_rules(small):
    _client, _device, chip = small
    with pytest.raises(flows.FlowError, match="超出芯片容量"):
        flows.plan_write(chip, bytes(chip.capacity + 2))
    plan = flows.plan_write(chip, b"\x00" * 1001)
    assert plan.padded == 1 and plan.length == 1002
    assert any("补 1 个 FF" in n for n in plan.notes) and any("文件小于芯片容量" in n for n in plan.notes)


def test_verify_reports_first_mismatch(small):
    client, device, chip = small
    data = bytearray(device.chips[4].mem[:300 * 1024])
    assert flows.verify(client, chip, bytes(data), 0) is None
    data[270 * 1024 + 5] ^= 0x10
    for byte_compare in (False, True):
        m = flows.verify(client, chip, bytes(data), 0, byte_compare=byte_compare)
        assert m.address == 270 * 1024 + 5


def test_erase_range_blank_checks_and_reports_progress(small):
    client, device, chip = small
    seen = []
    first, total = flows.erase(client, chip, 70000, 10, progress=seen.append)
    assert (first, total) == (65536, 65536)
    assert bytes(device.chips[4].mem[65536:131072]) == b"\xFF" * 65536
    assert device.chips[4].mem[65535] != 0xFF or device.chips[4].mem[65534] != 0xFF
    assert seen[-1].done == seen[-1].total


def test_abort_during_long_erase():
    client, device = make_client("iqr", speed=4 * 1024 * 1024)
    cancel = threading.Event()
    threading.Timer(0.15, cancel.set).start()
    with pytest.raises(DeviceError) as exc:
        client.erase_all(1, cancel=cancel)
    assert exc.value.status == P.Status.ABORTED
    assert client.pin_stat().manual is False  # 回到安全态
    client.ping()
    client.close()


def test_w25q256_needs_4_byte_addressing(tmp_path):
    client, device = make_client("spi")
    chip = client.chip_info(1)
    assert chip.chip_id == b"\xEF\x40\x19" and chip.capacity == 32 << 20 and chip.addr_bytes == 4
    top = chip.capacity - 8192
    data, _ = flows.read_range(client, chip, top, 8192)
    assert data == bytes(device.chips[1].mem[top:])
    flows.erase(client, chip, top, 8192)
    payload = os.urandom(8192)
    flows.write(client, chip, flows.plan_write(chip, payload, top, erase_first=False))
    assert bytes(device.chips[1].mem[top:]) == payload
    client.close()

    client3, _ = make_client("spi3")
    chip3 = client3.chip_info(1)
    assert chip3.addressable == 16 << 20
    with pytest.raises(flows.FlowError, match="4 字节寻址"):
        flows.read_to_file(client3, chip3, str(tmp_path / "x.bin"))
    with pytest.raises(flows.FlowError, match="4 字节寻址"):
        flows.plan_write(chip3, bytes(4096), 16 << 20)
    flows.check_range(chip3, 0, 16 << 20)  # 前 16MB 仍可用
    client3.close()


def test_eeprom_is_never_written_implicitly(sim):
    client, device = sim
    before = bytes(device.eeprom)
    info = client.board_info()
    assert info.valid and info.board_id == 3
    client.chips()
    client.eeprom_read(0, 256)
    client.pin_hold(1)
    client.pin_ident(2)
    client.pin_safe()
    assert bytes(device.eeprom) == before and device.eeprom_writes == 0 and device.eeid_text_commands == 0
    assert P.Cmd.EEPROM_WRITE not in device.log
    # 没有解锁参数的写入被固件拒绝
    import struct
    with pytest.raises(DeviceError) as exc:
        client._request(P.Cmd.EEPROM_WRITE, struct.pack("<IHH", 0, 0, 1) + b"\x00")
    assert exc.value.status == P.Status.LOCKED


def test_parse_text_probe_and_byte_ranges():
    lines = [
        "[usb] PROBE posted",
        "[session] EEPROM VALID id=0x0003 (ok)",
        "[session] IQR CE1 present=1 manuf=0x0001 device=0x227E ext=0x2201 rev=0x0001 "
        "CFI=0051 0052 0059 size=33554432 erase=131072 wb=64 name=S29GL256P (ok)",
        "[session] IQR CE2 present=0 manuf=0xFFFF device=0xFFFF ext=0xFFFF rev=0xFFFF "
        "CFI=FFFF FFFF FFFF size=0 erase=0 wb=0 name= (empty)",
        "[usb] session: IQR FLASH ID OK",
    ]
    board, chips = parse_text_probe(lines)
    assert board.valid and board.board_id == 0x0003
    assert chips[0].ready and chips[0].name == "S29GL256P" and chips[0].capacity == 33554432
    assert not chips[1].ready
    flash_board, flash_chips = parse_text_probe([
        "[session] EEPROM UNKNOWN blank=1 (blank)",
        "[session] FLASH OK manuf=0x0001 device=0x227E CE2 size=16777216 erase=131072 (S29)",
        "[usb] session: FLASH ID OK",
    ])
    assert flash_board.present and flash_board.blank and not flash_board.valid
    assert flash_chips[0].slot == 2 and flash_chips[0].capacity == 16777216
    assert flash_chips[0].name == "S29GL128"
    absent, _chips = parse_text_probe(["[session] EEPROM ABSENT: no ack"])
    assert absent is not None and not absent.present
    # 只有 NOR 探测、没有 EEPROM 行时，仍然要认出芯片
    _board, nor_chips = parse_text_probe([
        "[usb] session: NOR ID probe begin",
        "[nor] CE2 autoselect manuf=0x00C2 device=0x227E ext=0x2101",
        "[nor] CE2 CFI @10..12 = 0051 0052 0059 size=16777216",
        "[usb] session: FLASH ID OK",
    ])
    assert nor_chips[0].slot == 2 and nor_chips[0].ready and nor_chips[0].capacity == 16777216


def test_probe_ignores_stale_boot_flash_id():
    """上电探测残留的 FLASH ID OK 不能当成这次 PROBE 的结果。"""
    import time

    fresh = (
        "[usb] PROBE posted\r\n"
        "[usb] session: probe begin (EEPROM then board profile)\r\n"
        "[session] EEPROM VALID id=0x0001 (crc ok)\r\n"
        "[session] FLASH OK manuf=0x00C2 device=0x227E CE2 size=16777216 erase=131072 (CFI QRY + Autoselect OK)\r\n"
        "[usb] session: FLASH ID OK\r\n"
    )

    class Script:
        name = "script"

        def __init__(self):
            self.written = False
            self.stale_sent = False
            self.fresh_sent = False

        def write(self, data: bytes) -> None:
            self.written = True

        def read(self, timeout: float) -> bytes:
            time.sleep(min(timeout, 0.02))
            if not self.written:
                if not self.stale_sent:
                    self.stale_sent = True
                    return (
                        b"[usb] session: NOR ID probe begin\r\n"
                        b"[usb] session: FLASH ID OK\r\n"
                    )
                return b""
            if not self.fresh_sent:
                self.fresh_sent = True
                return fresh.encode()
            return b""

        def close(self) -> None:
            pass

    client = BurnerClient(Script())
    client.mode = MODE_TEXT
    client.probe_text()
    assert client.text_board is not None and client.text_board.valid and client.text_board.board_id == 0x0001
    assert client.text_chips[0].slot == 2 and client.text_chips[0].capacity == 16777216


def test_boot_flash_lines_still_identify_the_chip():
    """开机时已经打印的 16MB FLASH OK，不能因为随后的 PROBE 没有再报一遍就丢掉。"""
    import time

    boot = (
        "[usb] session: NOR ID probe begin\r\n"
        "[nor] CE2 autoselect manuf=0x0001 device=0x227E ext=0x2101\r\n"
        "[nor] CE2 CFI @10..12 = 0051 0052 0059 size=16777216\r\n"
        "[nor] result=0 ce=2 reason=CFI QRY + Autoselect OK\r\n"
        "[session] FLASH OK manuf=0x0001 device=0x227E CE2 size=16777216 erase=131072 "
        "(CFI QRY + Autoselect OK)\r\n"
        "[usb] session: FLASH ID OK\r\n"
    )

    class Script:
        name = "script"

        def __init__(self):
            self.written = False
            self.boot_sent = False

        def write(self, data: bytes) -> None:
            self.written = True

        def read(self, timeout: float) -> bytes:
            time.sleep(min(timeout, 0.02))
            if not self.written and not self.boot_sent:
                self.boot_sent = True
                return boot.encode()
            return b""

        def close(self) -> None:
            pass

    client = BurnerClient(Script())
    client.mode = MODE_TEXT
    client.probe_text()
    assert len(client.text_chips) == 1
    chip = client.text_chips[0]
    assert chip.ready and chip.slot == 2 and chip.capacity == 16777216 and chip.name == "S29GL128"
    assert client.text_board is None

    left = bytearray(b"\x11" * 100)
    right = bytearray(left)
    right[3] = 1
    right[4] = 1
    right[50] = 2
    assert compare.byte_diff_ranges(bytes(left), bytes(right)) == [(3, 4), (50, 50)]
    assert compare.byte_diff_ranges(b"abX", b"abYZZ") == [(2, 4)]
    assert compare.byte_diff_ranges(b"\xff" * 70000, b"\xff" * 70000) == []


def test_legacy_text_firmware_fallback():
    client, device = make_client("legacy")
    assert client.mode == MODE_TEXT and not client.supports(P.CAP_CHIP_READ)
    assert client.text_board is not None and client.text_board.valid and client.text_board.board_id == 0x0003
    assert any(c.name == "MX29GL128" for c in client.text_chips)
    client.pin_hold(2)
    st = client.pin_stat()
    assert st.manual and st.held_ce == 2 and len(st.pins) == 47
    assert "MX29GL128" in client.pin_ident(2)[0]
    with pytest.raises(DeviceError, match="WP"):
        client.pin_set("WP", False)
    with pytest.raises(DeviceError) as exc:
        client.read(1, 0, 16)
    assert exc.value.status == P.Status.UNSUPPORTED
    client.close()  # 关闭时自动 SAFE
    assert device._manual is False and device.eeid_text_commands == 0


def test_pins_return_to_safe_on_close(sim):
    client, device = sim
    client.pin_set("A5", False)
    client.pin_hold(4)
    assert device._pins["CE4"] == 0
    with pytest.raises(DeviceError) as exc:
        client.pin_set("WE", False)  # CE 为低时禁止拉低 WE#
    assert exc.value.status == P.Status.BAD_STATE
    client.close()
    assert all(v == 1 for v in device._pins.values())


def test_progress_tracker_numbers():
    now = [0.0]
    t = ProgressTracker(clock=lambda: now[0])
    t.update(Progress("读取", 0, 1000, 0, 1, 2))
    now[0] = 1.0
    s = t.update(Progress("读取", 123, 1000, 123, 1, 2))
    assert s.percent_text == "12.3%" and s.speed == 123 and round(s.eta, 2) == round(877 / 123, 2)
    assert s.overall_text == "6.2%" and s.eta_text == "00:07"
    now[0] = 2.0
    s = t.update(Progress("校验", 0, 500, 0, 2, 2))
    assert s.percent == 0 and s.eta is None and s.overall == 50.0
    now[0] = 3.0
    s = t.update(Progress("校验", 500, 500, 0, 2, 2))
    assert s.percent_text == "100.0%" and s.eta_text == "00:00"


def test_compare_block_map_and_raw_diffs():
    a = bytearray(b"\xFF" * 4 * 4096)
    a[0:4096] = b"\x11" * 4096
    a[4096:8192] = b"\x22" * 4096
    b = bytearray(a)
    b[4096 + 10] = 0x33
    b[4096 + 12] = 0x33
    b[3 * 4096:] = b"\x44" * 4096
    r = compare.analyze(bytes(a), bytes(b), 4096, 4, hide_blank=True, include_raw=True)
    kinds = [(row.kind, row.start, row.diff_bytes) for row in r.rows]
    assert (compare.KIND_SAME, 0, 0) in kinds
    assert (compare.KIND_DIFF, 4096, 2) in kinds
    assert (compare.KIND_ONLY_B, 3 * 4096, 4096) in kinds
    assert (compare.KIND_RAW, 4096 + 10, 2) in kinds
    assert not any(k[0] == compare.KIND_BLANK for k in kinds)
    assert r.diff_bytes == 4098 and "结论" in compare.to_csv(r)
    assert compare.analyze(bytes(a), bytes(a)).identical
    assert compare.analyze(b"\x00" * 10, b"\x00" * 14).diff_bytes == 4


def test_alias_detection(tmp_path):
    tile = os.urandom(integrity.TILE)
    good = tmp_path / "good.bin"
    good.write_bytes(os.urandom(integrity.TILE * 8) + b"\xFF" * integrity.TILE * 8)
    bad = tmp_path / "bad.bin"
    bad.write_bytes(tile * 8 + b"\xFF" * integrity.TILE * 8)
    assert integrity.describe_alias_problem(str(good)) is None
    assert "地址镜像" in integrity.describe_alias_problem(str(bad))
