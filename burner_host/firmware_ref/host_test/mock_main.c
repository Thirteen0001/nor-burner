/*
 * 在 PC 上把 bp_device 跑起来：标准输入当作 CDC OUT，标准输出当作 CDC IN，
 * 芯片、EEPROM 和引脚都是内存里的假件。tests/test_firmware_ref.py 用真正的
 * 上位机代码通过管道和它对话，用来验证 C 实现与上位机对协议的理解一致。
 *
 * 这个文件同时是一份“板级代码该怎么写”的样例：把 mock_* 换成真实驱动即可。
 *
 * 环境变量：MOCK_ERASE_US  每擦一块的延时（微秒），用于测试中止
 *           MOCK_CHATTER   非 0 时在空闲期间穿插调试打印，模拟 [usb] status
 */
#define _POSIX_C_SOURCE 200809L
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../bp_device.h"

#define NOR_SIZE    (1024u * 1024u)
#define NOR_BLOCK   (64u * 1024u)
#define SPI_SIZE    (32u * 1024u * 1024u)
#define SPI_BLOCK   4096u

static bp_device dev;
static uint8_t *nor, *spi;
static uint8_t eeprom[256];
static unsigned erase_us, chatter;

static const char *const nets[] = { "CE1", "CE2", "CE3", "CE4", "CE5", "RESET", "OE", "WE" };
static const char *const mcus[] = { "PG6", "PG7", "PG8", "PG9", "PG10", "PG11", "PD4", "PD5" };
#define NET_COUNT (sizeof(nets) / sizeof(nets[0]))
static uint8_t levels[NET_COUNT];
static uint8_t manual, held;

static void mock_tx(void *ctx, const uint8_t *data, uint32_t len)
{
    (void)ctx;
    while (len) {
        ssize_t n = write(STDOUT_FILENO, data, len);
        if (n <= 0) {
            exit(0);
        }
        data += n;
        len -= (uint32_t)n;
    }
}

static uint32_t mock_millis(void *ctx)
{
    struct timespec ts;
    (void)ctx;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static void mock_poll(void *ctx)
{
    struct pollfd fd = { STDIN_FILENO, POLLIN, 0 };
    uint8_t buf[512];
    (void)ctx;
    while (poll(&fd, 1, 0) > 0 && (fd.revents & POLLIN)) {
        ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        bp_device_feed(&dev, buf, (uint32_t)n);
    }
}

static void mock_text(void *ctx, uint8_t byte)
{
    static char line[80];
    static unsigned used;
    (void)ctx;
    if (byte == '\n' || byte == '\r') {
        if (used) {
            char out[120];
            line[used] = 0;
            used = 0;
            snprintf(out, sizeof(out), "[usb] text: %s\r\n", line);
            mock_tx(NULL, (const uint8_t *)out, (uint32_t)strlen(out));
        }
    } else if (used < sizeof(line) - 1) {
        line[used++] = (char)byte;
    }
}

/* ---- EEPROM ---- */

static bp_status mock_eeprom_read(void *ctx, uint16_t offset, uint8_t *buf, uint16_t len)
{
    (void)ctx;
    memcpy(buf, eeprom + offset, len);
    return BP_OK;
}

static bp_status mock_eeprom_write(void *ctx, uint16_t offset, const uint8_t *buf, uint16_t len)
{
    (void)ctx;
    memcpy(eeprom + offset, buf, len);
    return BP_OK;
}

/* ---- 芯片 ---- */

static bp_status mock_probe(void *ctx, uint8_t slot, bp_chip_info *out)
{
    (void)ctx;
    if (slot == 1) {
        out->state = BP_SLOT_READY;
        out->bus = BP_BUS_PARALLEL_NOR;
        out->addr_bytes = 4;
        out->data_width = 16;
        out->capacity = NOR_SIZE;
        out->erase_block = NOR_BLOCK;
        out->write_align = 2;
        out->flags = BP_CHIP_F_ERASE_ALL | BP_CHIP_F_FLASH_SEMANTICS;
        out->id_len = 4;
        memcpy(out->id, "\xC2\x7E\x0C\x01", 4);
        strcpy(out->name, "MOCK-NOR1M");
    } else if (slot == 2) {
        out->state = BP_SLOT_READY;
        out->bus = BP_BUS_SPI_NOR;
        out->addr_bytes = 4;        /* 32MB：驱动必须用 4 字节地址指令并如实上报 */
        out->data_width = 8;
        out->capacity = SPI_SIZE;
        out->erase_block = SPI_BLOCK;
        out->write_align = 1;
        out->page_size = 256;
        out->flags = BP_CHIP_F_ERASE_ALL | BP_CHIP_F_FLASH_SEMANTICS;
        out->id_len = 3;
        memcpy(out->id, "\xEF\x40\x19", 3);
        strcpy(out->name, "W25Q256");
    } else {
        out->state = BP_SLOT_EMPTY;
    }
    return BP_OK;
}

static uint8_t *chip_mem(uint8_t slot)
{
    return slot == 1 ? nor : slot == 2 ? spi : NULL;
}

static bp_status mock_read(void *ctx, uint8_t slot, uint8_t region, uint32_t address, uint8_t *buf, uint32_t len)
{
    uint8_t *mem = chip_mem(slot);
    (void)ctx;
    if (!mem || region) {
        return BP_NO_CHIP;
    }
    memcpy(buf, mem + address, len);
    return BP_OK;
}

static bp_status mock_erase_block(void *ctx, uint8_t slot, uint32_t address)
{
    uint8_t *mem = chip_mem(slot);
    (void)ctx;
    if (!mem) {
        return BP_NO_CHIP;
    }
    if (erase_us) {
        struct timespec ts = { erase_us / 1000000u, (long)(erase_us % 1000000u) * 1000L };
        nanosleep(&ts, NULL);
    }
    memset(mem + address, 0xFF, slot == 1 ? NOR_BLOCK : SPI_BLOCK);
    return BP_OK;
}

static bp_status mock_program(void *ctx, uint8_t slot, uint32_t address, const uint8_t *buf, uint32_t len)
{
    uint8_t *mem = chip_mem(slot);
    (void)ctx;
    if (!mem) {
        return BP_NO_CHIP;
    }
    for (uint32_t i = 0; i < len; i++) {
        mem[address + i] &= buf[i];     /* 和真 Flash 一样只能 1→0 */
    }
    return BP_OK;
}

/* ---- 引脚 ---- */

static void mock_pin_safe(void *ctx)
{
    (void)ctx;
    memset(levels, 1, sizeof(levels));
    manual = 0;
    held = 0;
}

static bp_status mock_pin_hold(void *ctx, uint8_t slot)
{
    if (slot < 1 || slot > 5) {
        return BP_BAD_ARG;
    }
    mock_pin_safe(ctx);
    levels[slot - 1] = 0;
    manual = 1;
    held = slot;
    return BP_OK;
}

static bp_status mock_pin_set(void *ctx, const char *net, uint8_t level)
{
    int ce_low = 0;
    (void)ctx;
    if (strcmp(net, "WP") == 0 || strcmp(net, "WP#") == 0) {
        return BP_WP_HARDWARE;      /* WP# 硬件接 VIO，没有可控的 MCU 引脚 */
    }
    for (unsigned i = 0; i < 5; i++) {
        ce_low |= levels[i] == 0;
    }
    for (unsigned i = 0; i < NET_COUNT; i++) {
        if (strcmp(net, nets[i]) == 0) {
            /* 片选有效时不允许手动拉低 WE#，反之亦然：避免误触发写时序 */
            if ((i == 7 && !level && ce_low) || (i < 5 && !level && levels[7] == 0)) {
                return BP_BAD_STATE;
            }
            levels[i] = level;
            manual = 1;
            return BP_OK;
        }
    }
    return BP_BAD_ARG;
}

static void mock_pin_stat(void *ctx, bp_pin_status *out)
{
    (void)ctx;
    out->manual = manual;
    out->held_ce = held;
    out->remain_ms = manual ? 5000 : 0;
    out->count = NET_COUNT;
    for (unsigned i = 0; i < NET_COUNT; i++) {
        strcpy(out->pins[i].net, nets[i]);
        strcpy(out->pins[i].mcu, mcus[i]);
        out->pins[i].mode = manual ? 1 : 2;
        out->pins[i].odr = levels[i];
        out->pins[i].idr = levels[i];
    }
}

static const bp_port port = {
    .tx = mock_tx,
    .millis = mock_millis,
    .pin_safe = mock_pin_safe,
    .poll = mock_poll,
    .text_byte = mock_text,
    .eeprom_size = sizeof(eeprom),
    .eeprom_read = mock_eeprom_read,
    .eeprom_write = mock_eeprom_write,
    .slot_count = 5,
    .chip_probe = mock_probe,
    .chip_read = mock_read,
    .chip_erase_block = mock_erase_block,
    .chip_program = mock_program,
    .pin_hold = mock_pin_hold,
    .pin_set = mock_pin_set,
    .pin_stat = mock_pin_stat,
    .fw_major = 2, .fw_minor = 0, .fw_patch = 0,
    .name = "bp_device host mock",
    .build = __DATE__,
};

int main(void)
{
    static const uint8_t desc[16] = { 'B', 'R', 'D', '1', 0x00, 0x03, 0x01, 0, 0, 0, 0, 0, 0, 0, 0x2F, 0xB8 };
    uint8_t buf[4096];
    uint32_t x = 12345;

    erase_us = getenv("MOCK_ERASE_US") ? (unsigned)atoi(getenv("MOCK_ERASE_US")) : 0;
    chatter = getenv("MOCK_CHATTER") ? (unsigned)atoi(getenv("MOCK_CHATTER")) : 0;
    nor = malloc(NOR_SIZE);
    spi = malloc(SPI_SIZE);
    if (!nor || !spi) {
        return 1;
    }
    memset(nor, 0xFF, NOR_SIZE);
    memset(spi, 0xFF, SPI_SIZE);
    for (uint32_t i = 0; i < NOR_SIZE / 2; i++) {
        x = x * 1664525u + 1013904223u;
        nor[i] = (uint8_t)(x >> 24);
    }
    /* 让 16MB 上下两半内容不同，3 字节地址的实现会在这里露馅 */
    for (uint32_t i = 0; i < 4096; i++) {
        spi[i] = (uint8_t)i;
        spi[0x1000000u + i] = (uint8_t)(i * 7u + 1u);
    }
    memset(eeprom, 0xFF, sizeof(eeprom));
    memcpy(eeprom, desc, sizeof(desc));
    mock_pin_safe(NULL);
    bp_device_init(&dev, &port);

    for (;;) {
        ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        if (chatter && !bp_device_is_busy(&dev)) {
            static const char msg[] = "[usb] status: session=1 led_mode=2 manual=0 cdc=1\r\n";
            mock_tx(NULL, (const uint8_t *)msg, sizeof(msg) - 1);
        }
        bp_device_feed(&dev, buf, (uint32_t)n);
        bp_device_tick(&dev);
    }
    bp_device_reset(&dev);
    return 0;
}
