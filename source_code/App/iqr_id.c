/* Minimal port of ACTIVE R/demo F407ZG identify path (not codex alternate).
 * Probe/reset/CFI/ID. A16-A18 are PG12-PG14 GPIO. No NOR program/erase code.
 * All entry points called only by Session_Task, profile 0003.
 */
#include "iqr_id.h"
#include "main.h"
#include "flash_bus.h"
#include "burner_config.h"
#include "flash_s29gl128s.h"
#include <string.h>
#include <stdio.h>
#include "iqr_bbus.h"
#include "nor_id.h"
#include "FreeRTOS.h"
#include "task.h"
static iqr_id_info_t s_last;

/* Live bus evidence, filled AFTER FlashBus calls return. Does not change
 * SelectSlot/ReadWord/WriteWord. Session_Task probe only. */
static uint8_t s_ev_ce, s_ev_prof;
volatile uint32_t g_bus_ev_magic;
volatile uint32_t g_bus_ev_init[16];
volatile uint32_t g_bus_ev_ce[5][8];
volatile uint32_t g_bus_ev_cmd[5][2][2][8]; /* slot, profile, 0=after CFI wr, 1=after CFI rd 0x10 */

static void bus_ev_fill(volatile uint32_t *t, uint32_t a, uint32_t b)
{
    t[0]=a; t[1]=b; t[2]=HAL_GetTick();
    t[3]=GPIOG->ODR; t[4]=GPIOG->IDR;
    t[5]=GPIOC->ODR; t[6]=GPIOC->IDR;
    t[7]=FSMC_Bank1->BTCR[0];
}

static void bus_ev_fill_init(void)
{
    g_bus_ev_init[0]=HAL_GetTick();
    g_bus_ev_init[1]=FSMC_Bank1->BTCR[0];
    g_bus_ev_init[2]=FSMC_Bank1->BTCR[1];
    g_bus_ev_init[3]=FSMC_Bank1E->BWTR[0];
    g_bus_ev_init[4]=GPIOD->MODER;
    g_bus_ev_init[5]=GPIOD->AFR[0];
    g_bus_ev_init[6]=GPIOD->AFR[1];
    g_bus_ev_init[7]=GPIOE->MODER;
    g_bus_ev_init[8]=GPIOE->AFR[0];
    g_bus_ev_init[9]=GPIOE->AFR[1];
    g_bus_ev_init[10]=GPIOF->MODER;
    g_bus_ev_init[11]=GPIOF->AFR[0];
    g_bus_ev_init[12]=GPIOF->AFR[1];
    g_bus_ev_init[13]=GPIOG->MODER;
    g_bus_ev_init[14]=GPIOG->AFR[0];
    g_bus_ev_init[15]=GPIOG->AFR[1];
}

/*
 * LCD constraint (same as R): PD11/PD12/PD13 are LCD CS/DC/BL, not FSMC A16/A17/A18.
 * A16=PG12, A17=PG13, A18=PG14, GPIO. State LED is PC0/PC1.
 * STM32F407 FSMC AF on PG12/13/14 is NE4/A24/A25, so A16-A18 stay GPIO-driven.
 * FSMC word accesses mask bit16-18 so unused FSMC high address pins stay quiet.
 */
#define FLASH_GPIO_A16_PIN   GPIO_PIN_12
#define FLASH_GPIO_A17_PIN   GPIO_PIN_13
#define FLASH_GPIO_A18_PIN   GPIO_PIN_14
#define FLASH_GPIO_A16_A18   (FLASH_GPIO_A16_PIN | FLASH_GPIO_A17_PIN | FLASH_GPIO_A18_PIN)
#define FLASH_WORD_A16_A18_MASK  (0x7uL << 16)

static const uint16_t g_ce_pins[BURNER_FLASH_SLOT_COUNT] =
{
    GPIO_PIN_6, GPIO_PIN_7, GPIO_PIN_8, GPIO_PIN_9, GPIO_PIN_10
};

void FlashBus_DeselectAll(void)
{
    HAL_GPIO_WritePin(GPIOG, GPIO_PIN_6 | GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10, GPIO_PIN_SET);
}

void FlashBus_InitSafePins(void)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOG_CLK_ENABLE();
    FlashBus_DeselectAll();
    HAL_GPIO_WritePin(GPIOG, GPIO_PIN_11, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOG, FLASH_GPIO_A16_A18, GPIO_PIN_RESET);

    gpio.Pin = GPIO_PIN_6 | GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 |
               FLASH_GPIO_A16_A18;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOG, &gpio);
    FlashBus_DeselectAll();
}

void FlashBus_InitFsmc(void)
{
    /* Name kept for existing callers. The bus is GPIO, not FSMC. */
    NorId_InitPins();
}

uint8_t FlashBus_SelectSlot(uint8_t slot)
{
    if (slot >= BURNER_FLASH_SLOT_COUNT)
    {
        return 0u;
    }

    FlashBus_DeselectAll();
    __NOP();
    __NOP();
    HAL_GPIO_WritePin(GPIOG, g_ce_pins[slot], GPIO_PIN_RESET);
    __NOP();
    return 1u;
}

void FlashBus_ResetTarget(void)
{
    HAL_GPIO_WritePin(GPIOG, GPIO_PIN_11, GPIO_PIN_RESET);
    HAL_Delay(1);
    HAL_GPIO_WritePin(GPIOG, GPIO_PIN_11, GPIO_PIN_SET);
    HAL_Delay(1);
}

uint16_t FlashBus_ReadWord(uint32_t word_address)
{
    return NorBus_ReadWord(word_address);
}

void FlashBus_WriteWord(uint32_t word_address, uint16_t value)
{
    NorBus_WriteWord(word_address, value);
}

static uint16_t (*s_rd)(uint32_t) = FlashBus_ReadWord;
static void (*s_wr)(uint32_t, uint16_t) = FlashBus_WriteWord;
static void bus_use_fsmc(void)
{
    s_rd = FlashBus_ReadWord;
    s_wr = FlashBus_WriteWord;
}
static void bus_use_gpio(void)
{
    s_rd = IqrBbus_ReadWord;
    s_wr = IqrBbus_WriteWord;
}

#define CMD_RESET 0x00F0u
#define CMD_ID_ENTRY 0x0090u
#define CMD_CFI_ENTRY 0x0098u
#define CMD_DATA_UNLOCK_1 0x00AAu
#define CMD_DATA_UNLOCK_2 0x0055u
typedef struct {
    uint32_t cfi_entry_addr;
    uint32_t unlock_1_addr;
    uint32_t unlock_2_addr;
    const char *name;
} flash_command_profile_t;
/* x16: TSOP nor_id.c / R demo word addresses.
 * x8:  byte-style AAA/555 also used by the R probe fallback.
 * x16-byteshift: same commands with a <<1 on the address pins
 * (CFI 0x55 -> 0xAA, unlock 0x555/0x2AA -> 0xAAA/0x554). */
static const flash_command_profile_t g_command_profiles[] = {
    {0x55u, 0x555u, 0x2AAu, "x16"},
    {0xAAu, 0xAAAu, 0x555u, "x8"},
    {0xAAu, 0xAAAu, 0x554u, "x16-byteshift"}
};
static uint8_t s_trace;

static uint8_t is_idle_word(uint16_t v)
{
    if ((v == 0x0000u) || (v == 0xFFFFu) || (v == 0xFFF3u) ||
        (v == 0xFFF7u) || (v == 0xFFFBu) || (v == 0xF7F7u)) {
        return 1u;
    }
    return 0u;
}

static uint8_t is_cmd_echo(uint16_t v)
{
    if ((v == 0x0090u) || (v == 0x0098u) || (v == 0x00AAu) ||
        (v == 0x0055u) || (v == 0x00F0u) || (v == 0x00A0u)) {
        return 1u;
    }
    return 0u;
}

static void trace_bus_pins(const char *tag)
{
    uint32_t g = GPIOG->IDR;
    uint32_t d = GPIOD->IDR;
    uint8_t ce1 = ((g & GPIO_PIN_6) == 0u) ? 1u : 0u;
    uint8_t ce2 = ((g & GPIO_PIN_7) == 0u) ? 1u : 0u;
    uint8_t ce3 = ((g & GPIO_PIN_8) == 0u) ? 1u : 0u;
    uint8_t ce4 = ((g & GPIO_PIN_9) == 0u) ? 1u : 0u;
    uint8_t ce5 = ((g & GPIO_PIN_10) == 0u) ? 1u : 0u;
    uint8_t rst = ((g & GPIO_PIN_11) != 0u) ? 1u : 0u;
    uint8_t oe  = ((d & GPIO_PIN_4) != 0u) ? 1u : 0u;
    uint8_t we  = ((d & GPIO_PIN_5) != 0u) ? 1u : 0u;
    uint8_t ne  = ((d & GPIO_PIN_7) != 0u) ? 1u : 0u;
    if (s_trace == 0u) {
        return;
    }
    printf("[iqr] PINS %s CE1=%u CE2=%u CE3=%u CE4=%u CE5=%u RST=%c OE=%c WE=%c NE1=%c G_IDR=0x%08lX D_IDR=0x%08lX BCR=0x%08lX\r\n",
           tag, (unsigned)ce1, (unsigned)ce2, (unsigned)ce3, (unsigned)ce4, (unsigned)ce5,
           rst ? 'H' : 'L', oe ? 'H' : 'L', we ? 'H' : 'L', ne ? 'H' : 'L',
           (unsigned long)g, (unsigned long)d, (unsigned long)FSMC_Bank1->BTCR[0]);
}

static void settle_ms(uint32_t ms)
{
    HAL_Delay(ms);
}
static void unlock(const flash_command_profile_t *profile)
{
    taskENTER_CRITICAL();
    s_wr(profile->unlock_1_addr, CMD_DATA_UNLOCK_1);
    s_wr(profile->unlock_2_addr, CMD_DATA_UNLOCK_2);
    taskEXIT_CRITICAL();
}
static uint16_t cfi_read_u16(uint32_t address)
{
    uint16_t low = s_rd(address) & 0x00FFu;
    uint16_t high = s_rd(address + 1u) & 0x00FFu;
    return (uint16_t)(low | (high << 8));
}
void S29GL128S_Reset(void) { s_wr(0u, CMD_RESET); }
static uint8_t cfi_is_valid(const flash_probe_info_t *info)
{
    return (info->cfi_q == 'Q' &&
            info->cfi_r == 'R' &&
            info->cfi_y == 'Y') ? 1u : 0u;
}

static uint8_t looks_like_empty_bus(const flash_probe_info_t *info)
{
    if (is_idle_word(info->manufacturer_id) != 0u)
    {
        return 1u;
    }

    if (info->manufacturer_id == CMD_ID_ENTRY &&
        info->device_id_1 == CMD_ID_ENTRY &&
        info->cfi_q == (uint8_t)CMD_CFI_ENTRY &&
        info->cfi_r == (uint8_t)CMD_CFI_ENTRY &&
        info->cfi_y == (uint8_t)CMD_CFI_ENTRY)
    {
        return 1u;
    }

    return 0u;
}

static void read_cfi(flash_probe_info_t *info, const flash_command_profile_t *profile)
{
    uint16_t size_exp;
    uint16_t buffer_exp;
    uint16_t region_count;
    uint16_t region_index;
    uint32_t sector_size = 0u;
    uint32_t total_sector_bytes = 0u;
    uint8_t uniform_sector = 1u;
    uint32_t region_start_byte = 0u;

    S29GL128S_Reset();
    settle_ms(2u);
    taskENTER_CRITICAL();
    s_wr(profile->cfi_entry_addr, CMD_CFI_ENTRY);
    taskEXIT_CRITICAL();
    settle_ms(2u);
    if (s_ev_ce < 5u && s_ev_prof < 2u) {
        bus_ev_fill(g_bus_ev_cmd[s_ev_ce][s_ev_prof][0], profile->cfi_entry_addr, CMD_CFI_ENTRY);
    }
    info->cfi_q_raw = s_rd(0x10u);
    info->cfi_q = (uint8_t)(info->cfi_q_raw & 0x00FFu);
    if (s_ev_ce < 5u && s_ev_prof < 2u) {
        bus_ev_fill(g_bus_ev_cmd[s_ev_ce][s_ev_prof][1], 0x10u, info->cfi_q);
    }
    info->cfi_r_raw = s_rd(0x11u);
    info->cfi_r = (uint8_t)(info->cfi_r_raw & 0x00FFu);
    info->cfi_y_raw = s_rd(0x12u);
    info->cfi_y = (uint8_t)(info->cfi_y_raw & 0x00FFu);
    {
        uint16_t q20 = s_rd(0x20u);
        uint16_t r22 = s_rd(0x22u);
        uint16_t y24 = s_rd(0x24u);
        if (s_trace != 0u) {
            printf("[iqr] CFI %s @10=0x%04X @11=0x%04X @12=0x%04X @20=0x%04X @22=0x%04X @24=0x%04X\r\n",
                   profile->name,
                   (unsigned)info->cfi_q_raw, (unsigned)info->cfi_r_raw, (unsigned)info->cfi_y_raw,
                   (unsigned)q20, (unsigned)r22, (unsigned)y24);
        }
        /* If QRY is at the byte-shifted table, use those words. */
        if (!((info->cfi_q == (uint8_t)'Q') && (info->cfi_r == (uint8_t)'R') && (info->cfi_y == (uint8_t)'Y')) &&
            (((q20 & 0x00FFu) == (uint16_t)'Q') && ((r22 & 0x00FFu) == (uint16_t)'R') &&
             ((y24 & 0x00FFu) == (uint16_t)'Y'))) {
            info->cfi_q_raw = q20;
            info->cfi_r_raw = r22;
            info->cfi_y_raw = y24;
            info->cfi_q = (uint8_t)(q20 & 0x00FFu);
            info->cfi_r = (uint8_t)(r22 & 0x00FFu);
            info->cfi_y = (uint8_t)(y24 & 0x00FFu);
        }
    }
    size_exp = s_rd(0x27u) & 0x00FFu;
    buffer_exp = s_rd(0x2Au) & 0x00FFu;
    region_count = s_rd(0x2Cu) & 0x00FFu;

    for (region_index = 0u; region_index < region_count && region_index < 4u; ++region_index)
    {
        uint32_t region_base = 0x2Du + ((uint32_t)region_index * 4u);
        uint32_t block_count = (uint32_t)cfi_read_u16(region_base) + 1u;
        uint32_t block_size = (uint32_t)cfi_read_u16(region_base + 2u) * 256u;
        flash_erase_region_t *region = &info->erase_regions[region_index];

        if (block_size == 0u)
        {
            uniform_sector = 0u;
            continue;
        }

        if (sector_size == 0u)
        {
            sector_size = block_size;
        }
        else if (sector_size != block_size)
        {
            uniform_sector = 0u;
        }

        region->start_byte = region_start_byte;
        region->block_size_bytes = block_size;
        region->block_count = block_count;
        region_start_byte += block_count * block_size;
        total_sector_bytes += block_count * block_size;
    }

    info->cfi_size_exp = (uint8_t)size_exp;
    info->cfi_buffer_exp = (uint8_t)buffer_exp;
    S29GL128S_Reset();

    info->capacity_bytes = (size_exp < 31u) ? (1UL << size_exp) : 0u;
    info->sector_size_bytes = ((uniform_sector != 0u) && (total_sector_bytes == info->capacity_bytes)) ? sector_size : 0u;
    info->write_buffer_bytes = (buffer_exp < 16u) ? (uint16_t)(1u << buffer_exp) : 0u;
    info->erase_region_count = (uint8_t)((region_count < 4u) ? region_count : 4u);
}

static void read_id(flash_probe_info_t *info, const flash_command_profile_t *profile)
{
    S29GL128S_Reset();
    settle_ms(2u);
    /* Whole AA/55/90 burst in one critical section, matching the working
     * TSOP nor_id path. Interrupts must not glitch WE#/OE#/DQ mid-sequence. */
    taskENTER_CRITICAL();
    s_wr(profile->unlock_1_addr, CMD_DATA_UNLOCK_1);
    s_wr(profile->unlock_2_addr, CMD_DATA_UNLOCK_2);
    s_wr(profile->unlock_1_addr, CMD_ID_ENTRY);
    taskEXIT_CRITICAL();
    settle_ms(2u);
    info->manufacturer_id = s_rd(0x0000u);
    info->device_id_1 = s_rd(0x0001u);
    info->device_id_2 = s_rd(0x000Eu);
    info->device_id_3 = s_rd(0x000Fu);
    {
        uint16_t id2 = s_rd(0x0002u);
        uint16_t id3 = s_rd(0x0003u);
        if (s_trace != 0u) {
            printf("[iqr] AUTOSEL %s @0=0x%04X @1=0x%04X @2=0x%04X @3=0x%04X @E=0x%04X @F=0x%04X\r\n",
                   profile->name,
                   (unsigned)info->manufacturer_id, (unsigned)info->device_id_1,
                   (unsigned)id2, (unsigned)id3,
                   (unsigned)info->device_id_2, (unsigned)info->device_id_3);
        }
        /* Byte-addressed Autoselect: device word often sits at 0x02. */
        if (is_idle_word(info->device_id_1) != 0u && is_idle_word(id2) == 0u) {
            info->device_id_1 = id2;
        }
    }
    S29GL128S_Reset();
}

static void classify(flash_probe_info_t *info)
{
    uint8_t valid_cfi = cfi_is_valid(info);

    if (looks_like_empty_bus(info) != 0u)
    {
        info->state = FLASH_PROBE_EMPTY;
        strcpy(info->model_name, "EMPTY");
        return;
    }

    if ((is_cmd_echo(info->manufacturer_id) != 0u) &&
        (is_cmd_echo(info->device_id_1) != 0u || is_idle_word(info->device_id_1) != 0u))
    {
        info->state = FLASH_PROBE_EMPTY;
        strcpy(info->model_name, "ECHO");
        return;
    }

    if (valid_cfi == 0u)
    {
        info->state = FLASH_PROBE_CFI_ERROR;
        strcpy(info->model_name, "CFI ERR");
        return;
    }

    if (info->manufacturer_id == 0x0001u &&
        info->device_id_1 == 0x227Eu &&
        info->device_id_2 == 0x2221u)
    {
        info->state = FLASH_PROBE_READY;
        if (info->cfi_size_exp == 24u)
        {
            strcpy(info->model_name, "S29GL128S90TF102");
        }
        else if (info->cfi_size_exp == 23u)
        {
            strcpy(info->model_name, "S29GL064S90TF102");
        }
        else
        {
            strcpy(info->model_name, "S29GL");
        }
        return;
    }

    if (info->manufacturer_id == 0x00C2u)
    {
        info->state = FLASH_PROBE_READY;
        if (info->cfi_size_exp == 24u)
        {
            strcpy(info->model_name, "MX29GL128ELT2I-90G");
        }
        else if (info->cfi_size_exp == 23u)
        {
            strcpy(info->model_name, "MX29GL064ELT2I-90G");
        }
        else
        {
            strcpy(info->model_name, "MX29GL");
        }
        return;
    }

    info->state = FLASH_PROBE_UNKNOWN;
    strcpy(info->model_name, "UNKNOWN");
}

void S29GL128S_Probe(flash_probe_info_t *info)
{
    flash_probe_info_t candidate;
    uint8_t i;

    memset(info, 0, sizeof(*info));
    strcpy(info->model_name, "EMPTY");

    for (i = 0u; i < (sizeof(g_command_profiles) / sizeof(g_command_profiles[0])); ++i)
    {
        memset(&candidate, 0, sizeof(candidate));
        strcpy(candidate.model_name, "EMPTY");
        candidate.command_profile = (uint8_t)(i + 1u);
        s_ev_prof = i;

        /* TSOP nor_id.c order: Autoselect first, then CFI. */
        read_id(&candidate, &g_command_profiles[i]);
        read_cfi(&candidate, &g_command_profiles[i]);
        classify(&candidate);
        if (s_trace != 0u) {
            printf("[iqr] TRY %s state=%u manuf=0x%04X device=0x%04X ext=0x%04X rev=0x%04X cfi=%c%c%c raw=0x%04X,0x%04X,0x%04X name=%s\r\n",
                   g_command_profiles[i].name,
                   (unsigned)candidate.state,
                   (unsigned)candidate.manufacturer_id,
                   (unsigned)candidate.device_id_1,
                   (unsigned)candidate.device_id_2,
                   (unsigned)candidate.device_id_3,
                   (candidate.cfi_q ? candidate.cfi_q : 46),
                   (candidate.cfi_r ? candidate.cfi_r : 46),
                   (candidate.cfi_y ? candidate.cfi_y : 46),
                   (unsigned)candidate.cfi_q_raw,
                   (unsigned)candidate.cfi_r_raw,
                   (unsigned)candidate.cfi_y_raw,
                   candidate.model_name);
        }

        *info = candidate;
        if (candidate.state == FLASH_PROBE_READY || cfi_is_valid(&candidate) != 0u)
        {
            return;
        }
    }
}

void IqrId_InitPins(void)
{
    /* R does InitSafePins once at boot (already called from main), then
     * InitFsmc + ResetTarget once before ScanFlashSlots. Do the same here.
     * InitFsmc now enables GPIOC for A17/A18. */
    FlashBus_InitFsmc();
    FlashBus_ResetTarget();
}

static void slot_from_probe(iqr_slot_info_t *z, uint8_t ce, const flash_probe_info_t *p)
{
    z->ce = (uint8_t)(ce + 1u);
    z->manuf = p->manufacturer_id;
    z->device = p->device_id_1;
    z->device_ext = p->device_id_2;
    z->device_rev = p->device_id_3;
    z->cfi_q = p->cfi_q;
    z->cfi_r = p->cfi_r;
    z->cfi_y = p->cfi_y;
    z->size_bytes = p->capacity_bytes;
    z->erase_bytes = p->sector_size_bytes;
    z->write_buffer_bytes = p->write_buffer_bytes;

    /* FFFF/0000 after Autoselect/CFI is electrically indistinguishable from
     * an erased array read or a floating bus. Do not call this "absent". */
    if (p->state == FLASH_PROBE_READY) {
        z->present = 1u;
        strncpy(z->name, p->model_name, sizeof(z->name) - 1u);
        strncpy(z->reason, "CFI+ID classified", sizeof(z->reason) - 1u);
    } else if (p->cfi_q == 'Q' && p->cfi_r == 'R' && p->cfi_y == 'Y') {
        z->present = 1u;
        strncpy(z->name, p->model_name, sizeof(z->name) - 1u);
        strncpy(z->reason, "valid CFI, model unresolved", sizeof(z->reason) - 1u);
    } else if ((p->manufacturer_id != 0u && p->manufacturer_id != 0xFFFFu) ||
               (p->device_id_1 != 0u && p->device_id_1 != 0xFFFFu)) {
        z->present = 1u;
        strncpy(z->name, "UNKNOWN", sizeof(z->name) - 1u);
        strncpy(z->reason, "non-idle ID, not in table", sizeof(z->reason) - 1u);
    } else {
        z->present = 0xFFu; /* indeterminate */
        strncpy(z->name, "INDETERMINATE", sizeof(z->name) - 1u);
        strncpy(z->reason, "CFI/ID idle FFFF or 0000", sizeof(z->reason) - 1u);
    }
}


static int probe_is_classified(const flash_probe_info_t *p)
{
    if (p->state == FLASH_PROBE_READY) {
        return 1;
    }
    if (cfi_is_valid(p) != 0u) {
        return 1;
    }
    return 0;
}

static void print_write_snaps(uint8_t slot_1_to_5)
{
    uint8_t i;
    uint8_t n = IqrBbus_WriteSnapCount();
    for (i = 0u; i < n; i++) {
        IqrBbus_WrSnap s;
        IqrBbus_WriteSnapAt(i, &s);
        printf("[bbus] WR slot=%u cmd=0x%04X addr=0x%06lX pinA=0x%06lX dq_odr=0x%04X dq_idr=0x%04X OE=%c WE=%c NE1=%c RST=%c CE=0x%02X\r\n",
               (unsigned)slot_1_to_5,
               (unsigned)s.value,
               (unsigned long)s.word_address,
               (unsigned long)s.pin_addr,
               (unsigned)s.dq_odr,
               (unsigned)s.dq_idr,
               s.oe ? 'H' : 'L',
               s.we ? 'H' : 'L',
               s.ne ? 'H' : 'L',
               s.rst ? 'H' : 'L',
               (unsigned)s.ce_low);
    }
}

static void print_dq_regs(uint8_t slot_1_to_5, const char *tag)
{
    uint32_t d[8];
    uint32_t e[8];
    uint16_t dq;
    IqrBbus_LastDqRegs(d, e, &dq);
    printf("[bbus] DQREG slot=%u %s dq=0x%04X\r\n",
           (unsigned)slot_1_to_5, tag, (unsigned)dq);
    printf("[bbus] DQREG D MODER=0x%08lX AFR0=0x%08lX AFR1=0x%08lX OTYPER=0x%08lX PUPDR=0x%08lX IDR=0x%08lX ODR=0x%08lX LCKR=0x%08lX\r\n",
           (unsigned long)d[0], (unsigned long)d[1], (unsigned long)d[2], (unsigned long)d[3],
           (unsigned long)d[4], (unsigned long)d[5], (unsigned long)d[6], (unsigned long)d[7]);
    printf("[bbus] DQREG E MODER=0x%08lX AFR0=0x%08lX AFR1=0x%08lX OTYPER=0x%08lX PUPDR=0x%08lX IDR=0x%08lX ODR=0x%08lX LCKR=0x%08lX\r\n",
           (unsigned long)e[0], (unsigned long)e[1], (unsigned long)e[2], (unsigned long)e[3],
           (unsigned long)e[4], (unsigned long)e[5], (unsigned long)e[6], (unsigned long)e[7]);
}

static void fill_gpio_ev(iqr_slot_info_t *z, const flash_probe_info_t *gp,
                         uint16_t arr0_ne1h, uint16_t arr0)
{
    z->gpio_arr0_ne1h = arr0_ne1h;
    z->gpio_arr0 = arr0;
    z->gpio_manuf = gp->manufacturer_id;
    z->gpio_device = gp->device_id_1;
    z->gpio_ext = gp->device_id_2;
    z->gpio_rev = gp->device_id_3;
    z->gpio_cfi[0] = gp->cfi_q_raw;
    z->gpio_cfi[1] = gp->cfi_r_raw;
    z->gpio_cfi[2] = gp->cfi_y_raw;
    z->gpio_mid_dq = IqrBbus_LastMidDq();
    IqrBbus_LastMid(&z->gpio_mid_oe, &z->gpio_mid_we, &z->gpio_mid_ne,
                    &z->gpio_mid_rst, 0, 0, 0);
}

static void probe_one_slot(uint8_t ce, iqr_slot_info_t *z)
{
    flash_probe_info_t fsmc_p;
    flash_probe_info_t gpio_p;
    uint16_t fsmc_arr0;
    uint16_t arr0_ne1h;
    uint16_t gpio_arr0;

    memset(&fsmc_p, 0, sizeof(fsmc_p));
    memset(&gpio_p, 0, sizeof(gpio_p));
    if (z != 0) {
        memset(z, 0, sizeof(*z));
    }

    IqrId_InitPins();
    settle_ms(2u);
    if (FlashBus_SelectSlot(ce) == 0u) {
        return;
    }
    settle_ms(1u);
    s_ev_ce = ce;
    s_trace = (ce == 0u) ? 1u : 0u;
    bus_use_fsmc();
    trace_bus_pins("fsmc-selected");
    fsmc_arr0 = FlashBus_ReadWord(0x0000u);
    if (s_trace != 0u) {
        printf("[iqr] FSMC arr0=0x%04X (before cmd)\r\n", (unsigned)fsmc_arr0);
    }
    S29GL128S_Probe(&fsmc_p);
    FlashBus_DeselectAll();

    /* GPIO cycles: NE1 high sample, then hold NE1 low for CFI/ID.
     * Mid-cycle OE#/WE#/NE1/DQ are captured inside IqrBbus_ReadWord. */
    IqrBbus_Enter();
    FlashBus_ResetTarget();
    settle_ms(2u);
    if (FlashBus_SelectSlot(ce) == 0u) {
        IqrBbus_Leave();
        FlashBus_DeselectAll();
        return;
    }
    settle_ms(1u);
    IqrBbus_SetNe1(1u);
    arr0_ne1h = IqrBbus_ReadWord(0x0000u);
    IqrBbus_SetNe1(0u);
    gpio_arr0 = IqrBbus_ReadWord(0x0000u);
    if (ce == 0u || ce == 2u) {
        print_dq_regs((uint8_t)(ce + 1u), "arr0");
    }
    trace_bus_pins("gpio-selected");
    if (s_trace != 0u) {
        printf("[iqr] GPIO arr0 NE1H=0x%04X NE1L=0x%04X\r\n",
               (unsigned)arr0_ne1h, (unsigned)gpio_arr0);
    }
    /* Re-drive selected CE low and RESET# high without DeselectAll,
     * so CE cannot glitch high between array-read and the command burst. */
    HAL_GPIO_WritePin(GPIOG, g_ce_pins[ce], GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOG, GPIO_PIN_11, GPIO_PIN_SET);
    if (ce == 0u || ce == 2u) {
        IqrBbus_ClearWriteSnaps();
        IqrBbus_ArmWriteSnap(1u);
    }
    bus_use_gpio();
    S29GL128S_Probe(&gpio_p);
    if (ce == 0u || ce == 2u) {
        print_write_snaps((uint8_t)(ce + 1u));
        print_dq_regs((uint8_t)(ce + 1u), "after_probe");
        IqrBbus_ArmWriteSnap(0u);
        IqrBbus_ClearWriteSnaps();
    }
    IqrBbus_SetNe1(1u);
    FlashBus_DeselectAll();
    IqrBbus_Leave();
    bus_use_fsmc();
    FlashBus_DeselectAll();
    HAL_GPIO_WritePin(GPIOG, GPIO_PIN_11, GPIO_PIN_SET);

    if (z == 0) {
        return;
    }
    if (probe_is_classified(&gpio_p) || looks_like_empty_bus(&gpio_p) == 0u) {
        slot_from_probe(z, ce, &gpio_p);
        z->src = 1u;
    } else {
        slot_from_probe(z, ce, &fsmc_p);
        z->src = 0u;
    }
    z->fsmc_arr0 = fsmc_arr0;
    z->fsmc_manuf = fsmc_p.manufacturer_id;
    z->fsmc_device = fsmc_p.device_id_1;
    z->fsmc_cfi[0] = fsmc_p.cfi_q_raw;
    z->fsmc_cfi[1] = fsmc_p.cfi_r_raw;
    z->fsmc_cfi[2] = fsmc_p.cfi_y_raw;
    fill_gpio_ev(z, &gpio_p, arr0_ne1h, gpio_arr0);
}

iqr_id_result_t IqrId_Probe(iqr_id_info_t *out)
{
    uint8_t ce;
    uint8_t identified = 0u;

    memset(&s_last, 0, sizeof(s_last));
    memset((void *)g_bus_ev_init, 0, sizeof(g_bus_ev_init));
    memset((void *)g_bus_ev_ce, 0, sizeof(g_bus_ev_ce));
    memset((void *)g_bus_ev_cmd, 0, sizeof(g_bus_ev_cmd));
    g_bus_ev_magic = 0u;
    s_ev_ce = 0u;
    s_ev_prof = 0u;

    /* Same as R after boot SafePins: InitFsmc + ResetTarget, then Select+Probe+Deselect.
     * Session_Task is the only caller. LED/LCD use non-bus pins; SysTick heartbeat is PC13 BSRR. */
    IqrId_InitPins();
    bus_ev_fill_init();

    for (ce = 0u; ce < IQR_SLOT_COUNT; ce++) {
        if (FlashBus_SelectSlot(ce) == 0u) {
            continue;
        }
        s_ev_ce = ce;
        bus_ev_fill(g_bus_ev_ce[ce], ce, 0xCE000000u | (uint32_t)ce);
        probe_one_slot(ce, &s_last.slot[ce]);
        if (s_last.slot[ce].present == 1u) {
            if (s_last.first_ce == 0u) {
                s_last.first_ce = (uint8_t)(ce + 1u);
            }
            if (strncmp(s_last.slot[ce].reason, "CFI+ID classified", 17) == 0 ||
                strncmp(s_last.slot[ce].reason, "valid CFI", 9) == 0) {
                identified++;
            }
            s_last.present_count++;
        }
        FlashBus_DeselectAll();
    }

    FlashBus_DeselectAll();
    HAL_GPIO_WritePin(GPIOG, GPIO_PIN_11, GPIO_PIN_SET);
    g_bus_ev_magic = 0xCE0D2026u;

    if (identified != 0u) {
        s_last.result = IQR_ID_RESULT_OK;
        strncpy(s_last.reason, "at least one slot classified", sizeof(s_last.reason) - 1u);
    } else {
        s_last.result = IQR_ID_RESULT_FAIL;
        strncpy(s_last.reason, "no classified model; see per-slot raw", sizeof(s_last.reason) - 1u);
    }
    if (out != 0) {
        *out = s_last;
    }
    return s_last.result;
}

void IqrId_ProbeSlot(uint8_t slot_1_to_5, iqr_slot_info_t *out)
{
    uint8_t ce;
    if (out != 0) {
        memset(out, 0, sizeof(*out));
    }
    if (slot_1_to_5 < 1u || slot_1_to_5 > IQR_SLOT_COUNT) {
        return;
    }
    ce = (uint8_t)(slot_1_to_5 - 1u);
    probe_one_slot(ce, out);
}
const iqr_id_info_t *IqrId_Last(void)
{
    return &s_last;
}
