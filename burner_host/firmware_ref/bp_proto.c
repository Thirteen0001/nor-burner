#include "bp_proto.h"

#include <string.h>

uint16_t bp_crc16(const uint8_t *data, uint32_t len, uint16_t crc)
{
    while (len--) {
        crc ^= (uint16_t)(*data++ << 8);
        for (int i = 0; i < 8; i++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

uint32_t bp_crc32(const uint8_t *data, uint32_t len, uint32_t crc)
{
    /* 半字节查表：16 项表只占 64 字节 Flash，速度约为逐位算法的 4 倍 */
    static const uint32_t table[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
    };
    crc = ~crc;
    while (len--) {
        crc ^= *data++;
        crc = table[crc & 0x0Fu] ^ (crc >> 4);
        crc = table[crc & 0x0Fu] ^ (crc >> 4);
    }
    return ~crc;
}

void bp_build_header(uint8_t head[BP_HEADER_SIZE], uint8_t flags, uint16_t cmd, uint16_t seq,
                     uint16_t status, const uint8_t *payload, uint32_t length)
{
    head[0] = BP_SYNC0;
    head[1] = BP_SYNC1;
    head[2] = BP_PROTO_VERSION;
    head[3] = flags;
    bp_put16(head + 4, cmd);
    bp_put16(head + 6, seq);
    bp_put32(head + 8, length);
    bp_put32(head + 12, bp_crc32(payload, length, 0));
    bp_put16(head + 16, status);
    bp_put16(head + 18, bp_crc16(head, 18, 0xFFFFu));
}

void bp_parser_init(bp_parser *p, void (*on_frame)(void *, const bp_frame *),
                    void (*on_text)(void *, uint8_t), void *ctx)
{
    memset(p, 0, sizeof(*p));
    p->on_frame = on_frame;
    p->on_text = on_text;
    p->ctx = ctx;
}

static void drop_head_byte(bp_parser *p)
{
    if (p->on_text) {
        p->on_text(p->ctx, p->head[0]);
    }
    p->head_len--;
    memmove(p->head, p->head + 1, p->head_len);
}

static void deliver(bp_parser *p)
{
    bp_frame f;
    f.flags = p->head[3];
    f.cmd = bp_get16(p->head + 4);
    f.seq = bp_get16(p->head + 6);
    f.length = bp_get32(p->head + 8);
    f.status = bp_get16(p->head + 16);
    f.payload = p->payload;
    f.bad_crc = bp_crc32(p->payload, f.length, 0) != bp_get32(p->head + 12);
    p->head_len = 0;
    p->need = 0;
    p->got = 0;
    p->on_frame(p->ctx, &f);
}

/* 缓冲里的字节是否仍可能是帧头的开始；不是就逐字节交给文本通道 */
static void resync(bp_parser *p)
{
    while (p->head_len) {
        if (p->head[0] == BP_SYNC0 && (p->head_len < 2 || p->head[1] == BP_SYNC1)) {
            break;
        }
        drop_head_byte(p);
    }
}

/* on_frame 里可能再次调用 bp_parser_feed（长操作中泵入新数据以便响应 ABORT）。
 * 这时外层这批数据可能还剩一截没解析，必须先于新数据处理，否则字节顺序会乱。
 * 做法：交付帧之前把剩余部分登记到 pending，嵌套调用先把它消费掉。 */
static void deliver_with_rest(bp_parser *p, const uint8_t **data, uint32_t *len)
{
    p->pending = *data;
    p->pending_len = *len;
    deliver(p);
    *data = p->pending;
    *len = p->pending_len;
    p->pending_len = 0;
}

static void feed_bytes(bp_parser *p, const uint8_t *data, uint32_t len)
{
    while (len) {
        if (p->need) {
            uint32_t n = p->need - p->got;
            if (n > len) {
                n = len;
            }
            memcpy(p->payload + p->got, data, n);
            p->got += n;
            data += n;
            len -= n;
            if (p->got == p->need) {
                deliver_with_rest(p, &data, &len);
            }
            continue;
        }
        p->head[p->head_len++] = *data++;
        len--;
        resync(p);
        while (p->head_len == BP_HEADER_SIZE) {
            uint32_t length = bp_get32(p->head + 8);
            if (bp_crc16(p->head, 18, 0xFFFFu) != bp_get16(p->head + 18) || length > BP_MAX_PAYLOAD) {
                /* 碰巧出现的 A5 5A：丢掉第一个字节，从剩下的重新找 */
                drop_head_byte(p);
                resync(p);
                continue;
            }
            if (length == 0) {
                deliver_with_rest(p, &data, &len);
            } else {
                p->need = length;
                p->got = 0;
            }
            break;
        }
    }
}

void bp_parser_feed(bp_parser *p, const uint8_t *data, uint32_t len)
{
    if (p->pending_len) {
        const uint8_t *rest = p->pending;
        uint32_t n = p->pending_len;
        p->pending_len = 0;
        feed_bytes(p, rest, n);
    }
    feed_bytes(p, data, len);
}
