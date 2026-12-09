/*
 * BP1 设备端：命令分发、写入会话、长操作的进度与中止。
 *
 * 这一层不碰任何寄存器。板级代码通过 bp_port 提供：发送函数、时钟、EEPROM、
 * 芯片驱动（探测/读/擦一块/编程）和引脚诊断。新增一种芯片或扩展板只需要在
 * 板级的 chip_probe / chip_read / chip_erase_block / chip_program 里加分支，
 * 协议层和上位机都不用改。
 */
#ifndef BP_DEVICE_H
#define BP_DEVICE_H

#include "bp_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BP_MAX_SLOTS            8u
#define BP_MAX_REGIONS          4u
#define BP_MAX_PINS             64u
#define BP_WRITE_IDLE_MS        60000u  /* 一页要重试时整块会超过 5s，不能中途拆掉会话 */
#define BP_PROGRESS_STEP        (256u * 1024u)

enum { BP_SLOT_EMPTY = 0, BP_SLOT_READY = 1, BP_SLOT_UNKNOWN = 2 };
enum { BP_BUS_PARALLEL_NOR = 0, BP_BUS_SPI_NOR = 1, BP_BUS_I2C_EEPROM = 2 };

#define BP_CHIP_F_ERASE_ALL         (1u << 0)
#define BP_CHIP_F_FLASH_SEMANTICS   (1u << 1)   /* 只能把位从 1 写成 0 */
#define BP_CHIP_F_READ_ONLY         (1u << 2)

typedef struct {
    uint8_t  id;            /* 1 起；0 保留给主存储区 */
    uint32_t length;
    char     name[24];
} bp_region;

typedef struct {
    uint8_t  state;         /* BP_SLOT_* */
    uint8_t  bus;           /* BP_BUS_* */
    uint8_t  addr_bytes;    /* 驱动实际使用的地址字节数。W25Q256 必须是 4 */
    uint8_t  data_width;    /* 8 或 16 */
    uint32_t capacity;      /* 主存储区字节数 */
    uint32_t erase_block;   /* 0 表示不需要擦除 */
    uint16_t write_align;   /* 写入地址与长度必须是它的倍数 */
    uint16_t page_size;
    uint32_t flags;         /* BP_CHIP_F_* */
    uint8_t  id_len;
    uint8_t  id[8];
    char     name[32];
    uint8_t  region_count;
    bp_region regions[BP_MAX_REGIONS];
} bp_chip_info;

typedef struct {
    char    net[8];         /* "CE1"、"A0"、"DQ15" … */
    char    mcu[6];         /* "PG6" … */
    uint8_t mode;           /* 0 输入 1 输出 2 复用 3 模拟 */
    uint8_t odr;
    uint8_t idr;
} bp_pin_entry;

typedef struct {
    uint8_t  manual;        /* 1 = 引脚处于手动诊断模式 */
    uint8_t  held_ce;       /* 当前被拉低保持的片选，0 = 无 */
    uint32_t remain_ms;     /* 距离固件自动释放还剩多久 */
    uint16_t count;
    bp_pin_entry pins[BP_MAX_PINS];
} bp_pin_status;

typedef struct bp_port {
    void *ctx;

    /* ---- 必须提供 ---- */
    void     (*tx)(void *ctx, const uint8_t *data, uint32_t len);   /* 阻塞直到写进 CDC IN 端点 */
    uint32_t (*millis)(void *ctx);
    /* 回到安全态：全部 CE 高，RESET#/OE#/WE# 高，总线交还 FSMC。必须可重入、任何时候都能调用 */
    void     (*pin_safe)(void *ctx);

    /* ---- 长操作期间泵接收数据：从 CDC 接收环形缓冲取字节并调用 bp_device_feed()。
     *      不提供则长操作无法被 ABORT 打断。 ---- */
    void     (*poll)(void *ctx);
    /* 帧以外的字节（旧的文本命令行）。设备忙时不会回调。 */
    void     (*text_byte)(void *ctx, uint8_t byte);

    /* ---- 扩展板 EEPROM ---- */
    uint16_t   eeprom_size;                                         /* 0 = 没有 EEPROM 支持 */
    bp_status (*eeprom_read)(void *ctx, uint16_t offset, uint8_t *buf, uint16_t len);
    bp_status (*eeprom_write)(void *ctx, uint16_t offset, const uint8_t *buf, uint16_t len);

    /* ---- 目标芯片。slot 从 1 开始。address 始终是完整的 32 位字节地址。 ---- */
    uint8_t    slot_count;
    /* 只读识别。没有芯片时把 out->state 置为 BP_SLOT_EMPTY 并返回 BP_OK */
    bp_status (*chip_probe)(void *ctx, uint8_t slot, bp_chip_info *out);
    bp_status (*chip_read)(void *ctx, uint8_t slot, uint8_t region, uint32_t address, uint8_t *buf, uint32_t len);
    bp_status (*chip_erase_block)(void *ctx, uint8_t slot, uint32_t address);
    bp_status (*chip_program)(void *ctx, uint8_t slot, uint32_t address, const uint8_t *buf, uint32_t len);

    /* ---- 引脚诊断 ---- */
    bp_status (*pin_hold)(void *ctx, uint8_t slot);
    bp_status (*pin_set)(void *ctx, const char *net, uint8_t level);
    void      (*pin_stat)(void *ctx, bp_pin_status *out);

    /* ---- HELLO 里上报的信息 ---- */
    uint8_t     fw_major, fw_minor, fw_patch;
    const char *name;
    const char *build;
} bp_port;

typedef struct bp_device {
    const bp_port *port;
    bp_parser parser;
    uint8_t  tx[BP_MAX_PAYLOAD];        /* 应答载荷 / 读回比较用的工作区 */

    uint8_t  busy;                      /* 正在执行长操作 */
    uint8_t  abort;                     /* 长操作期间收到了 ABORT */
    uint8_t  pins_manual;               /* 经本协议进入过引脚手动模式，尚未回安全态 */
    uint16_t last_status, last_cmd;

    uint8_t  scanned;
    bp_chip_info chips[BP_MAX_SLOTS];

    struct {
        uint8_t  active;
        uint8_t  slot;
        uint32_t start, next, end;
        uint32_t crc, expect_crc;
        uint32_t last_len;
        uint32_t last_ms;
    } wr;

    bp_pin_status pins;
} bp_device;

void bp_device_init(bp_device *dev, const bp_port *port);

/* 把 CDC 收到的字节交给协议层。只能在主循环上下文调用，不要在 USB 中断里直接调用。 */
void bp_device_feed(bp_device *dev, const uint8_t *data, uint32_t len);

/* 主循环里周期调用：处理写入会话超时 */
void bp_device_tick(bp_device *dev);

/* USB 断开、DTR 掉线时调用：丢弃会话并回安全态 */
void bp_device_reset(bp_device *dev);

/* 为 1 时请暂停周期性的调试打印（[usb] status 之类），避免拖慢数据传输 */
static inline int bp_device_is_busy(const bp_device *dev) { return dev->busy || dev->wr.active; }

#ifdef __cplusplus
}
#endif
#endif
