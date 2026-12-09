from unified_host import eeprom
from unified_host import protocol as P
from unified_host.transport import KIND_BURNER, KIND_FORBIDDEN, KIND_OTHER, classify_port


def test_frame_roundtrip_with_text_noise():
    parser = P.FrameParser()
    raw = P.response(P.Cmd.CHIP_READ, 7, P.Status.OK, b"\xA5\x5A" + bytes(range(200)))
    stream = b"[usb] status: session=1\r\n" + raw + b"[pin] OK\r\n" + P.request(P.Cmd.PING, 8)
    items = []
    for i in range(0, len(stream), 7):  # 分片到达
        items += parser.feed(stream[i:i + 7])
    frames = [i for i in items if i[0] == "frame"]
    texts = [i[1] for i in items if i[0] == "text"]
    assert [f[1].cmd for f in frames] == [P.Cmd.CHIP_READ, P.Cmd.PING]
    assert frames[0][1].payload == b"\xA5\x5A" + bytes(range(200)) and not frames[0][2]
    assert texts == ["[usb] status: session=1", "[pin] OK"]


def test_bad_payload_crc_is_flagged():
    raw = bytearray(P.request(P.Cmd.PING, 1, b"hello"))
    raw[-1] ^= 1
    (kind, frame, bad), = P.FrameParser().feed(bytes(raw))
    assert kind == "frame" and bad


def test_hello_probe_has_no_line_terminator():
    # 旧文本固件按行解析：探测帧里不能有 CR/LF，否则会被当成一条命令执行
    raw = P.request(P.Cmd.HELLO, 0, bytes([P.PROTO_VERSION]))
    assert b"\r" not in raw and b"\n" not in raw


def test_eeprom_descriptor_matches_firmware_constants():
    # 固件 usb_cmd.c: s_eeid_tsop 的 CRC 为 E9DF，s_eeid_iqr 为 2FB8
    assert eeprom.build(0x0001) == bytes.fromhex("42524431000101000000000000 00E9DF".replace(" ", ""))
    assert eeprom.build(0x0003)[-2:] == bytes.fromhex("2FB8")
    assert eeprom.build(0x0002)[4:6] == b"\x00\x02"
    d = eeprom.parse(eeprom.build(0x0002))
    assert d.valid and d.board_id == 2
    assert eeprom.parse(b"\xFF" * 16).blank
    broken = bytearray(eeprom.build(3))
    broken[5] = 1
    assert not eeprom.parse(bytes(broken)).valid


def test_port_filter_avoids_com1_and_ftdi():
    assert classify_port("COM5", 0x0483, 0x5740)[0] == KIND_BURNER
    assert classify_port("COM1", None, None)[0] == KIND_FORBIDDEN
    assert classify_port("COM1", 0x0483, 0x5740)[0] == KIND_FORBIDDEN
    assert classify_port("COM7", 0x0403, 0x6001)[0] == KIND_FORBIDDEN
    assert classify_port("COM8", None, None, "USB Serial", "USB VID:PID=0403:6001")[0] == KIND_FORBIDDEN
    assert classify_port("COM9", 0x1A86, 0x7523)[0] == KIND_OTHER


def test_chip_info_roundtrip():
    info = P.ChipInfo(state=1, bus=P.BUS_SPI_NOR, addr_bytes=4, data_width=8, capacity=32 << 20,
                      erase_block=4096, write_align=1, page_size=256, flags=3, chip_id=b"\xEF\x40\x19",
                      name="W25Q256", regions=[P.Region(1, 256, "安全区")])
    back = P.ChipInfo.unpack(1, info.pack())
    assert back.name == "W25Q256" and back.id_text == "EF 40 19" and back.capacity == 32 << 20
    assert back.regions[0].name == "安全区" and back.addressable == 32 << 20
