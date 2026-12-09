/*
 * BP1 帧协议：帧格式、CRC 与字节流解析。规范见 docs/protocol.md。
 * 纯 C99，不依赖 HAL，可在 PC 上编译测试。
 */
#ifndef BP_PROTO_H
#define BP_PROTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BP_SYNC0            0xA5u
#define BP_SYNC1            0x5Au
#define BP_PROTO_VERSION    1u
#define BP_HEADER_SIZE      20u
#define BP_MAX_DATA         4096u               /* 单次读/写的数据上限 */
#define BP_MAX_PAYLOAD      (BP_MAX_DATA + 16u) /* 单帧载荷上限（含子头） */

#define BP_FLAG_RESPONSE    0x80u
#define BP_FLAG_EVENT       0x40u

#define BP_EEPROM_UNLOCK    0x52574545u /* "EEWR" */
#define BP_ERASE_UNLOCK     0x53415245u /* "ERAS" */

enum {
    BP_CMD_HELLO = 0x0001, BP_CMD_PING = 0x0002, BP_CMD_ABORT = 0x0003, BP_CMD_GET_LAST_ERROR = 0x0004,
    BP_CMD_BOARD_INFO = 0x0101, BP_CMD_EEPROM_READ = 0x0102, BP_CMD_EEPROM_WRITE = 0x0103,
    BP_CMD_CHIP_SCAN = 0x0201, BP_CMD_CHIP_INFO = 0x0202,
    BP_CMD_CHIP_READ = 0x0210, BP_CMD_CHIP_CRC = 0x0211, BP_CMD_CHIP_BLANK_CHECK = 0x0212,
    BP_CMD_CHIP_ERASE_RANGE = 0x0220, BP_CMD_CHIP_ERASE_ALL = 0x0221,
    BP_CMD_CHIP_WRITE_BEGIN = 0x0230, BP_CMD_CHIP_WRITE_DATA = 0x0231, BP_CMD_CHIP_WRITE_END = 0x0232,
    BP_CMD_PIN_SAFE = 0x0301, BP_CMD_PIN_HOLD = 0x0302, BP_CMD_PIN_SET = 0x0303, BP_CMD_PIN_STAT = 0x0304,
    BP_CMD_PIN_ID = 0x0305
};

typedef enum {
    BP_OK = 0, BP_UNSUPPORTED = 1, BP_BAD_ARG = 2, BP_OUT_OF_RANGE = 3, BP_BUSY = 4, BP_TIMEOUT = 5,
    BP_CHIP_ERROR = 6, BP_VERIFY_ERROR = 7, BP_NEEDS_ERASE = 8, BP_ABORTED = 9, BP_BAD_CRC = 10,
    BP_BAD_STATE = 11, BP_NO_CHIP = 12, BP_LOCKED = 13, BP_WP_HARDWARE = 14, BP_NO_BOARD = 15
} bp_status;

/* HELLO 能力位 */
#define BP_CAP_BOARD        (1u << 0)
#define BP_CAP_EEPROM_WRITE (1u << 1)
#define BP_CAP_CHIP_READ    (1u << 2)
#define BP_CAP_CHIP_ERASE   (1u << 3)
#define BP_CAP_CHIP_WRITE   (1u << 4)
#define BP_CAP_CHIP_CRC     (1u << 5)
#define BP_CAP_PIN_DIAG     (1u << 6)
#define BP_CAP_EVENTS       (1u << 7)

uint16_t bp_crc16(const uint8_t *data, uint32_t len, uint16_t crc); /* CCITT-FALSE，初值 0xFFFF */
uint32_t bp_crc32(const uint8_t *data, uint32_t len, uint32_t crc); /* 与 zlib 相同，初值 0 */

static inline uint16_t bp_get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t bp_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void bp_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void bp_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

typedef struct {
    uint8_t  flags;
    uint16_t cmd;
    uint16_t seq;
    uint16_t status;
    uint32_t length;
    const uint8_t *payload;
    uint8_t  bad_crc;   /* 载荷 CRC32 不符 */
} bp_frame;

typedef struct bp_parser {
    uint8_t  head[BP_HEADER_SIZE];
    uint8_t  head_len;
    uint32_t need;      /* 帧头已通过校验后，还要收的载荷字节数 */
    uint32_t got;
    uint8_t  payload[BP_MAX_PAYLOAD];
    const uint8_t *pending;     /* on_frame 执行期间，当前这批数据里还没解析的部分 */
    uint32_t pending_len;
    void (*on_frame)(void *ctx, const bp_frame *frame);
    void (*on_text)(void *ctx, uint8_t byte);   /* 不属于任何帧的字节，可为 NULL */
    void *ctx;
} bp_parser;

void bp_parser_init(bp_parser *p, void (*on_frame)(void *, const bp_frame *),
                    void (*on_text)(void *, uint8_t), void *ctx);
void bp_parser_feed(bp_parser *p, const uint8_t *data, uint32_t len);

/* 填写 20 字节帧头；载荷紧跟其后发送。 */
void bp_build_header(uint8_t head[BP_HEADER_SIZE], uint8_t flags, uint16_t cmd, uint16_t seq,
                     uint16_t status, const uint8_t *payload, uint32_t length);

#ifdef __cplusplus
}
#endif
#endif
