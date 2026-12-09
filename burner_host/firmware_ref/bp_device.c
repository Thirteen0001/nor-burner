#include "bp_device.h"

#include <string.h>

/* 处理函数把应答载荷写进 dev->tx，并通过 *out_len 返回长度。
 * 注意：请求载荷 f->payload 指向解析器内部缓冲，一旦调用 abort_requested()
 * （它会泵入新的接收数据）就不再有效，所以参数要先取出来。 */
typedef bp_status (*bp_handler)(bp_device *dev, const bp_frame *f, uint32_t *out_len);

static void send_frame(bp_device *dev, uint8_t flags, uint16_t cmd, uint16_t seq, bp_status status,
                       const uint8_t *payload, uint32_t len)
{
    uint8_t head[BP_HEADER_SIZE];
    bp_build_header(head, flags, cmd, seq, (uint16_t)status, payload, len);
    dev->port->tx(dev->port->ctx, head, BP_HEADER_SIZE);
    if (len) {
        dev->port->tx(dev->port->ctx, payload, len);
    }
}

static void send_progress(bp_device *dev, uint16_t cmd, uint16_t seq, uint8_t phase,
                          uint32_t done, uint32_t total, uint32_t address)
{
    uint8_t ev[16] = {0};
    ev[0] = phase;
    bp_put32(ev + 4, done);
    bp_put32(ev + 8, total);
    bp_put32(ev + 12, address);
    send_frame(dev, BP_FLAG_EVENT, cmd, seq, BP_OK, ev, sizeof(ev));
}

static void go_safe(bp_device *dev)
{
    dev->pins_manual = 0;
    dev->port->pin_safe(dev->port->ctx);
}

static int abort_requested(bp_device *dev)
{
    if (dev->port->poll) {
        dev->port->poll(dev->port->ctx);
    }
    return dev->abort;
}

static void copy_str(uint8_t *dst, const char *src, uint32_t size)
{
    uint32_t n = src ? (uint32_t)strlen(src) : 0;
    if (n > size - 1) {
        n = size - 1;
    }
    memset(dst, 0, size);
    if (n) {
        memcpy(dst, src, n);
    }
}

/* ------------------------------------------------------------------ 系统 */

static uint32_t capabilities(const bp_port *p)
{
    uint32_t caps = BP_CAP_EVENTS;
    if (p->eeprom_size && p->eeprom_read) caps |= BP_CAP_BOARD;
    if (p->eeprom_size && p->eeprom_write) caps |= BP_CAP_EEPROM_WRITE;
    if (p->chip_probe && p->chip_read) caps |= BP_CAP_CHIP_READ | BP_CAP_CHIP_CRC;
    if (p->chip_erase_block) caps |= BP_CAP_CHIP_ERASE;
    if (p->chip_program) caps |= BP_CAP_CHIP_WRITE;
    if (p->pin_hold && p->pin_set && p->pin_stat) caps |= BP_CAP_PIN_DIAG;
    return caps;
}

static bp_status h_hello(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    const bp_port *p = dev->port;
    uint8_t *o = dev->tx;
    (void)f;
    o[0] = BP_PROTO_VERSION;
    o[1] = 0;
    o[2] = p->fw_major;
    o[3] = p->fw_minor;
    o[4] = p->fw_patch;
    o[5] = 0;
    bp_put16(o + 6, BP_MAX_DATA);
    o[8] = p->slot_count;
    o[9] = 0;
    bp_put16(o + 10, 0);
    bp_put32(o + 12, capabilities(p));
    copy_str(o + 16, p->name, 32);
    copy_str(o + 48, p->build, 32);
    *out_len = 80;
    return BP_OK;
}

static bp_status h_ping(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    memcpy(dev->tx, f->payload, f->length);
    *out_len = f->length;
    return BP_OK;
}

static bp_status h_abort(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    (void)f;
    (void)out_len;
    dev->wr.active = 0;
    go_safe(dev);
    return BP_OK;
}

static bp_status h_last_error(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    (void)f;
    bp_put16(dev->tx, dev->last_status);
    bp_put16(dev->tx + 2, dev->last_cmd);
    *out_len = 4;
    return BP_OK;
}

/* ------------------------------------------------------------------ 扩展板 */

static bp_status h_board_info(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    const bp_port *p = dev->port;
    uint8_t *o = dev->tx;
    uint8_t raw[16];
    int present, blank = 1, valid;
    (void)f;
    if (!p->eeprom_size || !p->eeprom_read) {
        return BP_UNSUPPORTED;
    }
    present = p->eeprom_read(p->ctx, 0, raw, sizeof(raw)) == BP_OK;
    if (!present) {
        memset(raw, 0xFF, sizeof(raw));
    }
    for (unsigned i = 0; i < sizeof(raw); i++) {
        if (raw[i] != 0xFF) {
            blank = 0;
        }
    }
    /* "BRD1" + 板型(大端) + 版本 + 0×7 + CRC16(前 14 字节，大端) */
    valid = present && memcmp(raw, "BRD1", 4) == 0
            && bp_crc16(raw, 14, 0xFFFFu) == (uint16_t)((raw[14] << 8) | raw[15]);
    memset(o, 0, 26);
    o[0] = (uint8_t)present;
    o[1] = (uint8_t)valid;
    o[2] = (uint8_t)(present && blank);
    if (present && !blank && memcmp(raw, "BRD1", 4) == 0) {
        bp_put16(o + 4, (uint16_t)((raw[4] << 8) | raw[5]));
        o[6] = raw[6];
    }
    bp_put16(o + 8, p->eeprom_size);
    memcpy(o + 10, raw, 16);
    *out_len = 26;
    return BP_OK;
}

static bp_status h_eeprom_read(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    const bp_port *p = dev->port;
    uint32_t offset, length;
    bp_status st;
    if (!p->eeprom_size || !p->eeprom_read) {
        return BP_UNSUPPORTED;
    }
    if (f->length < 4) {
        return BP_BAD_ARG;
    }
    offset = bp_get16(f->payload);
    length = bp_get16(f->payload + 2);
    if (length == 0 || offset + length > p->eeprom_size || length > BP_MAX_DATA) {
        return BP_OUT_OF_RANGE;
    }
    st = p->eeprom_read(p->ctx, (uint16_t)offset, dev->tx, (uint16_t)length);
    if (st == BP_OK) {
        *out_len = length;
    }
    return st;
}

static bp_status h_eeprom_write(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    const bp_port *p = dev->port;
    uint32_t offset, length;
    (void)out_len;
    if (!p->eeprom_size || !p->eeprom_write) {
        return BP_UNSUPPORTED;
    }
    if (f->length < 8) {
        return BP_BAD_ARG;
    }
    /* 没有解锁字就拒绝：防止误发的帧改掉板 ID */
    if (bp_get32(f->payload) != BP_EEPROM_UNLOCK) {
        return BP_LOCKED;
    }
    offset = bp_get16(f->payload + 4);
    length = bp_get16(f->payload + 6);
    if (length == 0 || f->length - 8 != length || offset + length > p->eeprom_size) {
        return BP_OUT_OF_RANGE;
    }
    return p->eeprom_write(p->ctx, (uint16_t)offset, f->payload + 8, (uint16_t)length);
}

/* ------------------------------------------------------------------ 芯片 */

static void probe_slot(bp_device *dev, uint8_t slot)
{
    bp_chip_info *c = &dev->chips[slot - 1];
    memset(c, 0, sizeof(*c));
    if (!dev->port->chip_probe || dev->port->chip_probe(dev->port->ctx, slot, c) != BP_OK) {
        c->state = BP_SLOT_UNKNOWN;
    }
}

static uint8_t slot_count(const bp_device *dev)
{
    return dev->port->slot_count > BP_MAX_SLOTS ? BP_MAX_SLOTS : dev->port->slot_count;
}

static void scan_all(bp_device *dev)
{
    for (uint8_t s = 1; s <= slot_count(dev); s++) {
        probe_slot(dev, s);
    }
    dev->scanned = 1;
}

static const bp_chip_info *chip_at(bp_device *dev, uint8_t slot)
{
    if (slot < 1 || slot > slot_count(dev)) {
        return NULL;
    }
    if (!dev->scanned) {
        scan_all(dev);
    }
    return &dev->chips[slot - 1];
}

static bp_status h_chip_scan(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    uint8_t n = slot_count(dev);
    (void)f;
    if (!dev->port->chip_probe) {
        return BP_UNSUPPORTED;
    }
    dev->wr.active = 0;
    scan_all(dev);
    dev->tx[0] = n;
    for (uint8_t s = 0; s < n; s++) {
        dev->tx[1 + s] = dev->chips[s].state;
    }
    *out_len = 1u + n;
    return BP_OK;
}

static bp_status h_chip_info(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    const bp_chip_info *c;
    uint8_t *o = dev->tx;
    if (f->length < 1) {
        return BP_BAD_ARG;
    }
    c = chip_at(dev, f->payload[0]);
    if (!c) {
        return BP_BAD_ARG;
    }
    o[0] = c->state;
    o[1] = c->bus;
    o[2] = c->addr_bytes;
    o[3] = c->data_width;
    bp_put32(o + 4, c->capacity);
    bp_put32(o + 8, c->erase_block);
    bp_put16(o + 12, c->write_align);
    bp_put16(o + 14, c->page_size);
    bp_put32(o + 16, c->flags);
    o[20] = c->id_len > 8 ? 8 : c->id_len;
    memcpy(o + 21, c->id, 8);
    copy_str(o + 29, c->name, 32);
    o[61] = c->region_count > BP_MAX_REGIONS ? BP_MAX_REGIONS : c->region_count;
    o += 62;
    for (uint8_t i = 0; i < dev->tx[61]; i++) {
        o[0] = c->regions[i].id;
        bp_put32(o + 1, c->regions[i].length);
        copy_str(o + 5, c->regions[i].name, 24);
        o += 29;
    }
    *out_len = (uint32_t)(o - dev->tx);
    return BP_OK;
}

typedef struct {
    uint8_t slot, region;
    uint32_t address, length;
    const bp_chip_info *chip;
} bp_range;

/* 请求载荷：slot(1) region(1) 保留(2) address(4) length(4) */
static bp_status parse_range(bp_device *dev, const bp_frame *f, bp_range *r)
{
    uint32_t size;
    if (f->length < 12) {
        return BP_BAD_ARG;
    }
    r->slot = f->payload[0];
    r->region = f->payload[1];
    r->address = bp_get32(f->payload + 4);
    r->length = bp_get32(f->payload + 8);
    r->chip = chip_at(dev, r->slot);
    if (!r->chip || r->chip->state != BP_SLOT_READY) {
        return BP_NO_CHIP;
    }
    size = r->chip->capacity;
    if (r->region) {
        size = 0;
        for (uint8_t i = 0; i < r->chip->region_count && i < BP_MAX_REGIONS; i++) {
            if (r->chip->regions[i].id == r->region) {
                size = r->chip->regions[i].length;
            }
        }
        if (!size) {
            return BP_BAD_ARG;
        }
    }
    /* 用减法比较，避免 address + length 在 32 位上回绕 */
    if (r->length == 0 || r->address > size || r->length > size - r->address) {
        return BP_OUT_OF_RANGE;
    }
    return BP_OK;
}

static bp_status h_chip_read(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    bp_range r;
    bp_status st = parse_range(dev, f, &r);
    if (st != BP_OK) {
        return st;
    }
    if (!dev->port->chip_read) {
        return BP_UNSUPPORTED;
    }
    if (r.length > BP_MAX_DATA) {
        return BP_BAD_ARG;
    }
    bp_put32(dev->tx, r.address);
    st = dev->port->chip_read(dev->port->ctx, r.slot, r.region, r.address, dev->tx + 4, r.length);
    if (st == BP_OK) {
        *out_len = 4 + r.length;
    }
    return st;
}

static bp_status h_chip_crc(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    bp_range r;
    uint16_t cmd = f->cmd, seq = f->seq;
    uint32_t crc = 0, done = 0, mark = 0;
    bp_status st = parse_range(dev, f, &r);
    if (st != BP_OK) {
        return st;
    }
    if (!dev->port->chip_read) {
        return BP_UNSUPPORTED;
    }
    while (done < r.length) {
        uint32_t n = r.length - done > BP_MAX_DATA ? BP_MAX_DATA : r.length - done;
        st = dev->port->chip_read(dev->port->ctx, r.slot, r.region, r.address + done, dev->tx, n);
        if (st != BP_OK) {
            return st;
        }
        crc = bp_crc32(dev->tx, n, crc);
        done += n;
        if (done - mark >= BP_PROGRESS_STEP && done < r.length) {
            mark = done;
            if (abort_requested(dev)) {
                return BP_ABORTED;
            }
            send_progress(dev, cmd, seq, 0, done, r.length, r.address + done);
        }
    }
    bp_put32(dev->tx, crc);
    *out_len = 4;
    return BP_OK;
}

static bp_status h_blank_check(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    bp_range r;
    uint32_t done = 0, mark = 0;
    bp_status st = parse_range(dev, f, &r);
    if (st != BP_OK) {
        return st;
    }
    if (!dev->port->chip_read) {
        return BP_UNSUPPORTED;
    }
    while (done < r.length) {
        uint32_t n = r.length - done > BP_MAX_DATA ? BP_MAX_DATA : r.length - done;
        {
            /* A blank sector can return a different non-FF address on each
             * pass. A stored byte stays at the same offset and the same value. */
            uint32_t attempt;
            uint32_t seen = 0xFFFFFFFFU;
            uint8_t seen_byte = 0U;
            uint32_t hits = 0U;
            int clean = 0;
            for (attempt = 0U; attempt < 4U; attempt++) {
                uint32_t i;
                uint32_t found = 0xFFFFFFFFU;
                if (attempt != 0U) {
                    uint32_t t0 = dev->port->millis(dev->port->ctx);
                    while ((dev->port->millis(dev->port->ctx) - t0) < 2U) {
                    }
                }
                st = dev->port->chip_read(dev->port->ctx, r.slot, r.region,
                                          r.address + done, dev->tx, n);
                if (st != BP_OK) {
                    return st;
                }
                for (i = 0U; i < n; i++) {
                    if (dev->tx[i] == 0xFF) {
                        continue;
                    }
                    /* The first word of a burst is often the command echo.
                     * A later read of that same word is the cell. */
                    if (i < 2U) {
                        uint8_t again[2];
                        st = dev->port->chip_read(dev->port->ctx, r.slot, r.region,
                                                  r.address + done, again, 2);
                        if (st != BP_OK) {
                            return st;
                        }
                        if (again[0] == 0xFF && again[1] == 0xFF) {
                            i = 1U;
                            continue;
                        }
                    }
                    found = i;
                    break;
                }
                if (found == 0xFFFFFFFFU) {
                    clean = 1;
                    break;
                }
                if (found == seen && dev->tx[found] == seen_byte) {
                    hits++;
                } else {
                    seen = found;
                    seen_byte = dev->tx[found];
                    hits = 1U;
                }
            }
            if (clean == 0 && hits >= 3U) {
                uint8_t again[2];
                uint32_t t0 = dev->port->millis(dev->port->ctx);
                uint32_t where = (r.address + done + seen) & ~1U;
                while ((dev->port->millis(dev->port->ctx) - t0) < 20U) {
                }
                st = dev->port->chip_read(dev->port->ctx, r.slot, r.region, where, again, 2);
                if (st != BP_OK) {
                    return st;
                }
                if (!(again[0] == 0xFF && again[1] == 0xFF)) {
                    memset(dev->tx, 0, 8);
                    bp_put32(dev->tx + 4, where + (again[0] == 0xFF ? 1U : 0U));
                    *out_len = 8;
                    return BP_OK;
                }
            }
        }
        done += n;
        if (done - mark >= BP_PROGRESS_STEP && done < r.length) {
            mark = done;
            if (abort_requested(dev)) {
                return BP_ABORTED;
            }
        }
    }
    memset(dev->tx, 0, 8);
    dev->tx[0] = 1;
    *out_len = 8;
    return BP_OK;
}

static bp_status erase_blocks(bp_device *dev, uint16_t cmd, uint16_t seq, uint8_t slot,
                              uint32_t block, uint32_t start, uint32_t total)
{
    for (uint32_t done = 0; done < total; done += block) {
        bp_status st;
        if (abort_requested(dev)) {
            go_safe(dev);
            return BP_ABORTED;
        }
        st = dev->port->chip_erase_block(dev->port->ctx, slot, start + done);
        if (st != BP_OK) {
            go_safe(dev);
            return st;
        }
        if (done + block < total) {
            send_progress(dev, cmd, seq, 1, done + block, total, start + done + block);
        }
    }
    return BP_OK;
}

static bp_status erasable(const bp_device *dev, const bp_chip_info *c)
{
    if (!dev->port->chip_erase_block || (c->flags & BP_CHIP_F_READ_ONLY)) {
        return BP_UNSUPPORTED;
    }
    return c->erase_block ? BP_OK : BP_BAD_ARG;
}

static bp_status h_erase_range(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    bp_range r;
    uint16_t cmd = f->cmd, seq = f->seq;
    uint32_t block, start, total;
    bp_status st = parse_range(dev, f, &r);
    if (st != BP_OK) {
        return st;
    }
    st = erasable(dev, r.chip);
    if (st != BP_OK) {
        return st;
    }
    if (r.region) {
        return BP_BAD_ARG;
    }
    /* 向外对齐到擦除块；应答里把实际擦除的范围告诉上位机 */
    block = r.chip->erase_block;
    start = r.address - r.address % block;
    total = (r.address + r.length - start + block - 1) / block * block;
    dev->wr.active = 0;
    st = erase_blocks(dev, cmd, seq, r.slot, block, start, total);
    if (st != BP_OK) {
        return st;
    }
    bp_put32(dev->tx, start);
    bp_put32(dev->tx + 4, total);
    *out_len = 8;
    return BP_OK;
}

static bp_status h_erase_all(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    const bp_chip_info *c;
    uint16_t cmd = f->cmd, seq = f->seq;
    uint8_t slot;
    bp_status st;
    (void)out_len;
    if (f->length < 8) {
        return BP_BAD_ARG;
    }
    slot = f->payload[0];
    c = chip_at(dev, slot);
    if (!c || c->state != BP_SLOT_READY) {
        return BP_NO_CHIP;
    }
    if (bp_get32(f->payload + 4) != BP_ERASE_UNLOCK) {
        return BP_LOCKED;
    }
    st = erasable(dev, c);
    if (st != BP_OK) {
        return st;
    }
    dev->wr.active = 0;
    return erase_blocks(dev, cmd, seq, slot, c->erase_block, 0, c->capacity);
}

/* 请求载荷：slot(1) region(1) 保留(2) address(4) total(4) crc32(4) */
static bp_status h_write_begin(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    const bp_chip_info *c;
    uint32_t address, total;
    (void)out_len;
    if (f->length < 16) {
        return BP_BAD_ARG;
    }
    c = chip_at(dev, f->payload[0]);
    if (!c || c->state != BP_SLOT_READY) {
        return BP_NO_CHIP;
    }
    if (!dev->port->chip_program || (c->flags & BP_CHIP_F_READ_ONLY)) {
        return BP_UNSUPPORTED;
    }
    address = bp_get32(f->payload + 4);
    total = bp_get32(f->payload + 8);
    if (total == 0 || address > c->capacity || total > c->capacity - address) {
        return BP_OUT_OF_RANGE;
    }
    if (f->payload[1] || (c->write_align > 1 && (address % c->write_align || total % c->write_align))) {
        return BP_BAD_ARG;
    }
    dev->wr.active = 1;
    dev->wr.slot = f->payload[0];
    dev->wr.start = dev->wr.next = address;
    dev->wr.end = address + total;
    dev->wr.crc = 0;
    dev->wr.expect_crc = bp_get32(f->payload + 12);
    dev->wr.last_len = 0;
    dev->wr.last_ms = dev->port->millis(dev->port->ctx);
    return BP_OK;
}

static void write_ack(bp_device *dev, uint32_t *out_len)
{
    bp_put32(dev->tx, dev->wr.next - dev->wr.start);
    bp_put32(dev->tx + 4, dev->wr.crc);
    *out_len = 8;
}

/* 请求载荷：slot(1) region(1) 保留(2) address(4) data… */
static bp_status h_write_data(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    const bp_port *p = dev->port;
    const bp_chip_info *c;
    const uint8_t *data;
    uint32_t address, len;
    bp_status st;
    if (f->length < 8) {
        return BP_BAD_ARG;
    }
    if (!dev->wr.active || dev->wr.slot != f->payload[0]) {
        return BP_BAD_STATE;
    }
    address = bp_get32(f->payload + 4);
    data = f->payload + 8;
    len = f->length - 8;
    dev->wr.last_ms = p->millis(p->ctx);
    /* 上位机没收到应答而重发的上一块：不再编程，只重新确认 */
    if (len && len == dev->wr.last_len && address + len == dev->wr.next) {
        write_ack(dev, out_len);
        return BP_OK;
    }
    if (address != dev->wr.next || len == 0 || len > BP_MAX_DATA || len > dev->wr.end - address) {
        return BP_BAD_STATE;
    }
    c = &dev->chips[dev->wr.slot - 1];
    if (c->write_align > 1 && len % c->write_align) {
        return BP_BAD_ARG;
    }
    if (c->flags & BP_CHIP_F_FLASH_SEMANTICS) {
        /* Flash 只能把位从 1 写成 0。先读回比较，不能写的直接报错，而不是写出一片错数据 */
        st = p->chip_read(p->ctx, dev->wr.slot, 0, address, dev->tx, len);
        if (st != BP_OK) {
            dev->wr.active = 0;
            return st;
        }
        for (uint32_t i = 0; i < len; i++) {
            if ((dev->tx[i] & data[i]) != data[i]) {
                dev->wr.active = 0;
                return BP_NEEDS_ERASE;
            }
        }
    }
    st = p->chip_program(p->ctx, dev->wr.slot, address, data, len);
    if (st != BP_OK) {
        dev->wr.active = 0;
        go_safe(dev);
        return st;
    }
    dev->wr.next += len;
    dev->wr.crc = bp_crc32(data, len, dev->wr.crc);
    dev->wr.last_len = len;
    write_ack(dev, out_len);
    return BP_OK;
}

static bp_status h_write_end(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    if (f->length < 1) {
        return BP_BAD_ARG;
    }
    if (!dev->wr.active || dev->wr.slot != f->payload[0]) {
        return BP_BAD_STATE;
    }
    dev->wr.active = 0;
    if (dev->wr.next != dev->wr.end || dev->wr.crc != dev->wr.expect_crc) {
        return BP_VERIFY_ERROR;
    }
    write_ack(dev, out_len);
    return BP_OK;
}

/* ------------------------------------------------------------------ 引脚诊断 */

static bp_status h_pin_safe(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    (void)f;
    (void)out_len;
    go_safe(dev);
    return BP_OK;
}

static bp_status h_pin_hold(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    (void)out_len;
    if (!dev->port->pin_hold) {
        return BP_UNSUPPORTED;
    }
    if (f->length < 1) {
        return BP_BAD_ARG;
    }
    if (dev->wr.active) {
        return BP_BUSY;
    }
    dev->pins_manual = 1;
    return dev->port->pin_hold(dev->port->ctx, f->payload[0]);
}

/* 请求载荷：net[8]（0 结尾）level(1) */
static bp_status h_pin_set(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    char net[9];
    (void)out_len;
    if (!dev->port->pin_set) {
        return BP_UNSUPPORTED;
    }
    if (f->length < 9) {
        return BP_BAD_ARG;
    }
    if (dev->wr.active) {
        return BP_BUSY;
    }
    memcpy(net, f->payload, 8);
    net[8] = 0;
    dev->pins_manual = 1;
    return dev->port->pin_set(dev->port->ctx, net, f->payload[8] ? 1 : 0);
}

static bp_status h_pin_stat(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    bp_pin_status *st = &dev->pins;
    uint8_t *o = dev->tx;
    (void)f;
    if (!dev->port->pin_stat) {
        return BP_UNSUPPORTED;
    }
    memset(st, 0, sizeof(*st));
    dev->port->pin_stat(dev->port->ctx, st);
    if (st->count > BP_MAX_PINS) {
        st->count = BP_MAX_PINS;
    }
    o[0] = st->manual;
    o[1] = st->held_ce;
    bp_put16(o + 2, 0);
    bp_put32(o + 4, st->remain_ms);
    bp_put16(o + 8, st->count);
    o += 10;
    for (uint16_t i = 0; i < st->count; i++) {
        memcpy(o, st->pins[i].net, 8);
        memcpy(o + 8, st->pins[i].mcu, 6);
        o[7] = 0;
        o[13] = 0;
        o[14] = st->pins[i].mode;
        o[15] = st->pins[i].odr;
        o[16] = st->pins[i].idr;
        o += 17;
    }
    *out_len = (uint32_t)(o - dev->tx);
    return BP_OK;
}

/* 只读识别单个槽位，同时刷新缓存。应答：state(1) id_len(1) id[8] name[32] */
static bp_status h_pin_id(bp_device *dev, const bp_frame *f, uint32_t *out_len)
{
    const bp_chip_info *c;
    uint8_t slot;
    if (!dev->port->chip_probe) {
        return BP_UNSUPPORTED;
    }
    if (f->length < 1 || f->payload[0] < 1 || f->payload[0] > slot_count(dev)) {
        return BP_BAD_ARG;
    }
    if (dev->wr.active) {
        return BP_BUSY;
    }
    slot = f->payload[0];
    probe_slot(dev, slot);
    c = &dev->chips[slot - 1];
    dev->tx[0] = c->state;
    dev->tx[1] = c->id_len > 8 ? 8 : c->id_len;
    memcpy(dev->tx + 2, c->id, 8);
    copy_str(dev->tx + 10, c->name, 32);
    *out_len = 42;
    return BP_OK;
}

/* ------------------------------------------------------------------ 分发 */

static const struct {
    uint16_t cmd;
    uint8_t  slow;      /* 执行期间可能很久，允许被 ABORT 打断 */
    bp_handler fn;
} handlers[] = {
    { BP_CMD_HELLO, 0, h_hello },
    { BP_CMD_PING, 0, h_ping },
    { BP_CMD_ABORT, 0, h_abort },
    { BP_CMD_GET_LAST_ERROR, 0, h_last_error },
    { BP_CMD_BOARD_INFO, 0, h_board_info },
    { BP_CMD_EEPROM_READ, 0, h_eeprom_read },
    { BP_CMD_EEPROM_WRITE, 0, h_eeprom_write },
    { BP_CMD_CHIP_SCAN, 0, h_chip_scan },
    { BP_CMD_CHIP_INFO, 0, h_chip_info },
    { BP_CMD_CHIP_READ, 0, h_chip_read },
    { BP_CMD_CHIP_CRC, 1, h_chip_crc },
    { BP_CMD_CHIP_BLANK_CHECK, 1, h_blank_check },
    { BP_CMD_CHIP_ERASE_RANGE, 1, h_erase_range },
    { BP_CMD_CHIP_ERASE_ALL, 1, h_erase_all },
    { BP_CMD_CHIP_WRITE_BEGIN, 0, h_write_begin },
    { BP_CMD_CHIP_WRITE_DATA, 0, h_write_data },
    { BP_CMD_CHIP_WRITE_END, 0, h_write_end },
    { BP_CMD_PIN_SAFE, 0, h_pin_safe },
    { BP_CMD_PIN_HOLD, 0, h_pin_hold },
    { BP_CMD_PIN_SET, 0, h_pin_set },
    { BP_CMD_PIN_STAT, 0, h_pin_stat },
    { BP_CMD_PIN_ID, 0, h_pin_id },
};

static void on_frame(void *ctx, const bp_frame *f)
{
    bp_device *dev = (bp_device *)ctx;
    uint16_t cmd = f->cmd, seq = f->seq;
    bp_status st = BP_UNSUPPORTED;
    uint32_t out_len = 0;

    if (f->flags & (BP_FLAG_RESPONSE | BP_FLAG_EVENT)) {
        return;
    }
    if (dev->busy) {
        /* 长操作进行中（由 poll 泵进来的帧）：只认 ABORT，其余一律回 BUSY */
        if (cmd == BP_CMD_ABORT && !f->bad_crc) {
            dev->abort = 1;
            send_frame(dev, BP_FLAG_RESPONSE, cmd, seq, BP_OK, NULL, 0);
        } else {
            send_frame(dev, BP_FLAG_RESPONSE, cmd, seq, BP_BUSY, NULL, 0);
        }
        return;
    }
    if (f->bad_crc) {
        send_frame(dev, BP_FLAG_RESPONSE, cmd, seq, BP_BAD_CRC, NULL, 0);
        return;
    }
    for (unsigned i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++) {
        if (handlers[i].cmd == cmd) {
            /* 芯片命令（0x02xx）要用总线：手动拉着的引脚必须先放掉，否则会和 FSMC 时序打架 */
            if ((cmd & 0xFF00u) == 0x0200u && dev->pins_manual) {
                go_safe(dev);
            }
            dev->busy = handlers[i].slow;
            dev->abort = 0;
            st = handlers[i].fn(dev, f, &out_len);
            dev->busy = 0;
            break;
        }
    }
    if (st != BP_OK) {
        out_len = 0;
        dev->last_status = (uint16_t)st;
        dev->last_cmd = cmd;
    }
    send_frame(dev, BP_FLAG_RESPONSE, cmd, seq, st, dev->tx, out_len);
}

static void on_text(void *ctx, uint8_t byte)
{
    bp_device *dev = (bp_device *)ctx;
    if (!dev->busy && dev->port->text_byte) {
        dev->port->text_byte(dev->port->ctx, byte);
    }
}

void bp_device_init(bp_device *dev, const bp_port *port)
{
    memset(dev, 0, sizeof(*dev));
    dev->port = port;
    bp_parser_init(&dev->parser, on_frame, on_text, dev);
}

void bp_device_feed(bp_device *dev, const uint8_t *data, uint32_t len)
{
    bp_parser_feed(&dev->parser, data, len);
}

void bp_device_tick(bp_device *dev)
{
    /* BP_WRITE_IDLE_MS covers a chunk whose pages need a recovery gap. */
    if (dev->wr.active && dev->port->millis(dev->port->ctx) - dev->wr.last_ms > BP_WRITE_IDLE_MS) {
        dev->wr.active = 0;
        go_safe(dev);
    }
}

void bp_device_reset(bp_device *dev)
{
    dev->wr.active = 0;
    dev->abort = 1;     /* 若正处在长操作里，让它尽快退出 */
    dev->scanned = 0;
    dev->parser.head_len = 0;
    dev->parser.need = 0;
    dev->parser.got = 0;
    go_safe(dev);
}
