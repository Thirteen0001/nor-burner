#include "iqr_bbus.h"
#include "flash_bus.h"
#include "stm32f4xx_hal.h"

static uint16_t s_mid_dq;
static uint8_t s_mid_oe, s_mid_we, s_mid_ne, s_mid_rst;
static uint32_t s_mid_d, s_mid_e, s_mid_g;
static uint32_t s_dump_d[8];
static uint32_t s_dump_e[8];

#define DQ_D_MASK   (GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_14 | GPIO_PIN_15)
#define DQ_E_MASK   (GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15)
#define ADDR_F_MASK (GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15)
#define ADDR_G_LO   (GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5)
#define ADDR_G_A16  (GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14)
#define ADDR_E_MASK (GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_6)
#define CTRL_D_MASK (GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_7)

/* MODER bit pairs for GPIOD DQ pins 0,1,8,9,10,14,15. */
#define DQ_D_MODER_MASK (0x0000000FuL | (3uL << 16) | (3uL << 18) | (3uL << 20) | (3uL << 28) | (3uL << 30))
/* GPIOE DQ pins 7..15. */
#define DQ_E_MODER_MASK (0xFFFFuL << 14)

static void wait_cy(uint32_t cy)
{
    uint32_t start;
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    start = DWT->CYCCNT;
    while ((DWT->CYCCNT - start) < cy) {
    }
}

static void set_bits_mode(GPIO_TypeDef *port, uint32_t pinmask, uint32_t mode)
{
    uint32_t pin;
    uint32_t shift;
    uint32_t moder = port->MODER;
    for (pin = 0u; pin < 16u; pin++) {
        if ((pinmask & (1uL << pin)) != 0u) {
            shift = pin * 2u;
            moder &= ~(3uL << shift);
            moder |= (mode << shift);
        }
    }
    port->MODER = moder;
}

static void clear_afr(GPIO_TypeDef *port, uint32_t pinmask)
{
    uint32_t pin;
    uint32_t afr0 = port->AFR[0];
    uint32_t afr1 = port->AFR[1];
    for (pin = 0u; pin < 8u; pin++) {
        if ((pinmask & (1uL << pin)) != 0u) {
            afr0 &= ~(0xFuL << (pin * 4u));
        }
    }
    for (pin = 8u; pin < 16u; pin++) {
        if ((pinmask & (1uL << pin)) != 0u) {
            afr1 &= ~(0xFuL << ((pin - 8u) * 4u));
        }
    }
    port->AFR[0] = afr0;
    port->AFR[1] = afr1;
}

static void clear_pull(GPIO_TypeDef *port, uint32_t pinmask)
{
    uint32_t pin;
    uint32_t pupd = port->PUPDR;
    for (pin = 0u; pin < 16u; pin++) {
        if ((pinmask & (1uL << pin)) != 0u) {
            pupd &= ~(3uL << (pin * 2u));
        }
    }
    port->PUPDR = pupd;
}

static void set_bits_out_pp_fast(GPIO_TypeDef *port, uint32_t pinmask)
{
    uint32_t pin;
    uint32_t shift;
    uint32_t ospeed = port->OSPEEDR;
    uint32_t pupd = port->PUPDR;
    uint32_t otyper = port->OTYPER;
    for (pin = 0u; pin < 16u; pin++) {
        if ((pinmask & (1uL << pin)) != 0u) {
            shift = pin * 2u;
            ospeed |= (3uL << shift);
            pupd &= ~(3uL << shift);
            otyper &= ~(1uL << pin);
        }
    }
    port->OSPEEDR = ospeed;
    port->PUPDR = pupd;
    port->OTYPER = otyper;
    /* GPIO output first, then drop leftover FSMC AF so a later MODER glitch
     * cannot re-attach the pin to the peripheral. */
    set_bits_mode(port, pinmask, 1u);
    clear_afr(port, pinmask);
    set_bits_mode(port, pinmask, 1u);
}

static void dq_input(void)
{
    /* True high-Z input: no pull, push-pull field cleared, AFR cleared,
     * MODER=00. AFR must be cleared; leftover AF12 after FlashBus_InitFsmc
     * left PD0/PD1 (DQ2/DQ3) driving the last written command (0xF0/0x90
     * -> 0xFFF3, 0x98 -> 0xFFFB) even on vacant slots. */
    clear_pull(GPIOD, DQ_D_MASK);
    clear_pull(GPIOE, DQ_E_MASK);
    GPIOD->OTYPER &= ~DQ_D_MASK;
    GPIOE->OTYPER &= ~DQ_E_MASK;

    /* Switch to input first so the FSMC AF output driver (if still live)
     * is disconnected, then clear AFR, then force MODER again including
     * an explicit mask for PD0/PD1. */
    set_bits_mode(GPIOD, DQ_D_MASK, 0u);
    set_bits_mode(GPIOE, DQ_E_MASK, 0u);
    clear_afr(GPIOD, DQ_D_MASK);
    clear_afr(GPIOE, DQ_E_MASK);
    GPIOD->MODER = (GPIOD->MODER & ~DQ_D_MODER_MASK);
    GPIOE->MODER = (GPIOE->MODER & ~DQ_E_MODER_MASK);
    __DSB();
}

static void dq_write_bus(uint16_t v)
{
    uint32_t d_set = 0u;
    uint32_t d_rst = 0u;
    uint32_t e_set = 0u;
    uint32_t e_rst = 0u;

    if ((v & 0x0001u) != 0u) { d_set |= GPIO_PIN_14; } else { d_rst |= GPIO_PIN_14; }
    if ((v & 0x0002u) != 0u) { d_set |= GPIO_PIN_15; } else { d_rst |= GPIO_PIN_15; }
    if ((v & 0x0004u) != 0u) { d_set |= GPIO_PIN_0;  } else { d_rst |= GPIO_PIN_0;  }
    if ((v & 0x0008u) != 0u) { d_set |= GPIO_PIN_1;  } else { d_rst |= GPIO_PIN_1;  }
    if ((v & 0x2000u) != 0u) { d_set |= GPIO_PIN_8;  } else { d_rst |= GPIO_PIN_8;  }
    if ((v & 0x4000u) != 0u) { d_set |= GPIO_PIN_9;  } else { d_rst |= GPIO_PIN_9;  }
    if ((v & 0x8000u) != 0u) { d_set |= GPIO_PIN_10; } else { d_rst |= GPIO_PIN_10; }

    if ((v & 0x0010u) != 0u) { e_set |= GPIO_PIN_7;  } else { e_rst |= GPIO_PIN_7;  }
    if ((v & 0x0020u) != 0u) { e_set |= GPIO_PIN_8;  } else { e_rst |= GPIO_PIN_8;  }
    if ((v & 0x0040u) != 0u) { e_set |= GPIO_PIN_9;  } else { e_rst |= GPIO_PIN_9;  }
    if ((v & 0x0080u) != 0u) { e_set |= GPIO_PIN_10; } else { e_rst |= GPIO_PIN_10; }
    if ((v & 0x0100u) != 0u) { e_set |= GPIO_PIN_11; } else { e_rst |= GPIO_PIN_11; }
    if ((v & 0x0200u) != 0u) { e_set |= GPIO_PIN_12; } else { e_rst |= GPIO_PIN_12; }
    if ((v & 0x0400u) != 0u) { e_set |= GPIO_PIN_13; } else { e_rst |= GPIO_PIN_13; }
    if ((v & 0x0800u) != 0u) { e_set |= GPIO_PIN_14; } else { e_rst |= GPIO_PIN_14; }
    if ((v & 0x1000u) != 0u) { e_set |= GPIO_PIN_15; } else { e_rst |= GPIO_PIN_15; }

    GPIOD->BSRR = d_set | (d_rst << 16);
    GPIOE->BSRR = e_set | (e_rst << 16);
    set_bits_out_pp_fast(GPIOD, DQ_D_MASK);
    set_bits_out_pp_fast(GPIOE, DQ_E_MASK);
}

static uint16_t dq_pack(uint32_t d, uint32_t e)
{
    uint16_t v = 0u;
    if ((d & GPIO_PIN_14) != 0u) { v |= 0x0001u; }
    if ((d & GPIO_PIN_15) != 0u) { v |= 0x0002u; }
    if ((d & GPIO_PIN_0)  != 0u) { v |= 0x0004u; }
    if ((d & GPIO_PIN_1)  != 0u) { v |= 0x0008u; }
    if ((e & GPIO_PIN_7)  != 0u) { v |= 0x0010u; }
    if ((e & GPIO_PIN_8)  != 0u) { v |= 0x0020u; }
    if ((e & GPIO_PIN_9)  != 0u) { v |= 0x0040u; }
    if ((e & GPIO_PIN_10) != 0u) { v |= 0x0080u; }
    if ((e & GPIO_PIN_11) != 0u) { v |= 0x0100u; }
    if ((e & GPIO_PIN_12) != 0u) { v |= 0x0200u; }
    if ((e & GPIO_PIN_13) != 0u) { v |= 0x0400u; }
    if ((e & GPIO_PIN_14) != 0u) { v |= 0x0800u; }
    if ((e & GPIO_PIN_15) != 0u) { v |= 0x1000u; }
    if ((d & GPIO_PIN_8)  != 0u) { v |= 0x2000u; }
    if ((d & GPIO_PIN_9)  != 0u) { v |= 0x4000u; }
    if ((d & GPIO_PIN_10) != 0u) { v |= 0x8000u; }
    return v;
}

static uint16_t dq_read_bus(void)
{
    return dq_pack(GPIOD->IDR, GPIOE->IDR);
}

static uint16_t dq_read_from_odr(void)
{
    return dq_pack(GPIOD->ODR, GPIOE->ODR);
}

static void hold_addr_gpio(void)
{
    set_bits_out_pp_fast(GPIOF, ADDR_F_MASK);
    set_bits_out_pp_fast(GPIOG, ADDR_G_LO | ADDR_G_A16);
    set_bits_out_pp_fast(GPIOE, ADDR_E_MASK);
}

static void apply_addr(uint32_t a)
{
    uint32_t f_set = 0u, f_rst = 0u;
    uint32_t g_set = 0u, g_rst = 0u;
    uint32_t e_set = 0u, e_rst = 0u;
    unsigned i;
    static const uint16_t f_pins[10] = {
        GPIO_PIN_0, GPIO_PIN_1, GPIO_PIN_2, GPIO_PIN_3, GPIO_PIN_4,
        GPIO_PIN_5, GPIO_PIN_12, GPIO_PIN_13, GPIO_PIN_14, GPIO_PIN_15
    };
    for (i = 0u; i < 10u; i++) {
        if ((a & (1uL << i)) != 0u) { f_set |= f_pins[i]; } else { f_rst |= f_pins[i]; }
    }
    for (i = 0u; i < 6u; i++) {
        if ((a & (1uL << (10u + i))) != 0u) { g_set |= (1uL << i); } else { g_rst |= (1uL << i); }
    }
    if ((a & (1uL << 16)) != 0u) { g_set |= GPIO_PIN_12; } else { g_rst |= GPIO_PIN_12; }
    if ((a & (1uL << 17)) != 0u) { g_set |= GPIO_PIN_13; } else { g_rst |= GPIO_PIN_13; }
    if ((a & (1uL << 18)) != 0u) { g_set |= GPIO_PIN_14; } else { g_rst |= GPIO_PIN_14; }
    if ((a & (1uL << 19)) != 0u) { e_set |= GPIO_PIN_3; } else { e_rst |= GPIO_PIN_3; }
    if ((a & (1uL << 20)) != 0u) { e_set |= GPIO_PIN_4; } else { e_rst |= GPIO_PIN_4; }
    if ((a & (1uL << 21)) != 0u) { e_set |= GPIO_PIN_5; } else { e_rst |= GPIO_PIN_5; }
    if ((a & (1uL << 22)) != 0u) { e_set |= GPIO_PIN_6; } else { e_rst |= GPIO_PIN_6; }
    GPIOF->BSRR = f_set | (f_rst << 16);
    GPIOG->BSRR = g_set | (g_rst << 16);
    GPIOE->BSRR = e_set | (e_rst << 16);
}

static void fsmc_release(void)
{
    /* Disable Bank1 first so the controller stops pulsing OE#/WE#/NE1/DQ.
     * Then force-reset the block so leftover AF drivers cannot hold D2/D3.
     * Clock stays enabled so later debug reads of BTCR are safe; MBKEN
     * remains 0 after the reset. */
    __HAL_RCC_FSMC_CLK_ENABLE();
    FSMC_Bank1->BTCR[0] = 0x00000000u;
    __DSB();
    __HAL_RCC_FSMC_FORCE_RESET();
    __DSB();
    __HAL_RCC_FSMC_RELEASE_RESET();
    __HAL_RCC_FSMC_CLK_ENABLE();
    __DSB();
}

void IqrBbus_Enter(void)
{
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_GPIOF_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();

    /* Pre-load safe control levels into ODR, then take OE#/WE#/NE1 as
     * GPIO outputs high BEFORE releasing FSMC, so they never float. */
    GPIOD->BSRR = GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_7;
    set_bits_out_pp_fast(GPIOD, CTRL_D_MASK);

    fsmc_release();

    GPIOF->BSRR = ((uint32_t)ADDR_F_MASK << 16);
    GPIOG->BSRR = (((uint32_t)ADDR_G_LO | (uint32_t)ADDR_G_A16) << 16);
    GPIOE->BSRR = ((uint32_t)ADDR_E_MASK << 16);
    set_bits_out_pp_fast(GPIOF, ADDR_F_MASK);
    set_bits_out_pp_fast(GPIOG, ADDR_G_LO | ADDR_G_A16);
    set_bits_out_pp_fast(GPIOE, ADDR_E_MASK);

    dq_input();
    __DSB();
    wait_cy(200u);
}

void IqrBbus_Leave(void)
{
    GPIOD->BSRR = GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_7;
    dq_input();
    FlashBus_InitFsmc();
}

void IqrBbus_SetNe1(uint8_t high)
{
    if (high != 0u) {
        GPIOD->BSRR = GPIO_PIN_7;
    } else {
        GPIOD->BSRR = ((uint32_t)GPIO_PIN_7 << 16);
    }
    __DSB();
    wait_cy(40u);
}

static void capture_regs(uint16_t dq)
{
    uint32_t d = GPIOD->IDR;
    uint32_t e = GPIOE->IDR;
    uint32_t g = GPIOG->IDR;
    s_mid_dq = dq;
    s_mid_oe = ((d & GPIO_PIN_4) != 0u) ? 1u : 0u;
    s_mid_we = ((d & GPIO_PIN_5) != 0u) ? 1u : 0u;
    s_mid_ne = ((d & GPIO_PIN_7) != 0u) ? 1u : 0u;
    s_mid_rst = ((g & GPIO_PIN_11) != 0u) ? 1u : 0u;
    s_mid_d = d;
    s_mid_e = e;
    s_mid_g = g;
    s_dump_d[0] = GPIOD->MODER;
    s_dump_d[1] = GPIOD->AFR[0];
    s_dump_d[2] = GPIOD->AFR[1];
    s_dump_d[3] = GPIOD->OTYPER;
    s_dump_d[4] = GPIOD->PUPDR;
    s_dump_d[5] = d;
    s_dump_d[6] = GPIOD->ODR;
    s_dump_d[7] = GPIOD->LCKR;
    s_dump_e[0] = GPIOE->MODER;
    s_dump_e[1] = GPIOE->AFR[0];
    s_dump_e[2] = GPIOE->AFR[1];
    s_dump_e[3] = GPIOE->OTYPER;
    s_dump_e[4] = GPIOE->PUPDR;
    s_dump_e[5] = e;
    s_dump_e[6] = GPIOE->ODR;
    s_dump_e[7] = GPIOE->LCKR;
}

#define WR_SNAP_MAX 16u
static uint8_t s_wr_arm;
static uint8_t s_wr_n;
static IqrBbus_WrSnap s_wr_snap[WR_SNAP_MAX];

static uint32_t irq_lock(void)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    return primask;
}

static void irq_unlock(uint32_t primask)
{
    if (primask == 0u) {
        __enable_irq();
    }
}

static uint32_t addr_from_idr(void)
{
    uint32_t f = GPIOF->IDR;
    uint32_t g = GPIOG->IDR;
    uint32_t e = GPIOE->IDR;
    uint32_t a = 0u;
    if ((f & GPIO_PIN_0) != 0u) { a |= (1uL << 0); }
    if ((f & GPIO_PIN_1) != 0u) { a |= (1uL << 1); }
    if ((f & GPIO_PIN_2) != 0u) { a |= (1uL << 2); }
    if ((f & GPIO_PIN_3) != 0u) { a |= (1uL << 3); }
    if ((f & GPIO_PIN_4) != 0u) { a |= (1uL << 4); }
    if ((f & GPIO_PIN_5) != 0u) { a |= (1uL << 5); }
    if ((f & GPIO_PIN_12) != 0u) { a |= (1uL << 6); }
    if ((f & GPIO_PIN_13) != 0u) { a |= (1uL << 7); }
    if ((f & GPIO_PIN_14) != 0u) { a |= (1uL << 8); }
    if ((f & GPIO_PIN_15) != 0u) { a |= (1uL << 9); }
    if ((g & GPIO_PIN_0) != 0u) { a |= (1uL << 10); }
    if ((g & GPIO_PIN_1) != 0u) { a |= (1uL << 11); }
    if ((g & GPIO_PIN_2) != 0u) { a |= (1uL << 12); }
    if ((g & GPIO_PIN_3) != 0u) { a |= (1uL << 13); }
    if ((g & GPIO_PIN_4) != 0u) { a |= (1uL << 14); }
    if ((g & GPIO_PIN_5) != 0u) { a |= (1uL << 15); }
    if ((g & GPIO_PIN_12) != 0u) { a |= (1uL << 16); }
    if ((g & GPIO_PIN_13) != 0u) { a |= (1uL << 17); }
    if ((g & GPIO_PIN_14) != 0u) { a |= (1uL << 18); }
    if ((e & GPIO_PIN_3) != 0u) { a |= (1uL << 19); }
    if ((e & GPIO_PIN_4) != 0u) { a |= (1uL << 20); }
    if ((e & GPIO_PIN_5) != 0u) { a |= (1uL << 21); }
    if ((e & GPIO_PIN_6) != 0u) { a |= (1uL << 22); }
    return a;
}

static uint8_t ce_low_from_idr(void)
{
    uint32_t g = GPIOG->IDR;
    uint8_t m = 0u;
    if ((g & GPIO_PIN_6) == 0u) { m |= 0x01u; }
    if ((g & GPIO_PIN_7) == 0u) { m |= 0x02u; }
    if ((g & GPIO_PIN_8) == 0u) { m |= 0x04u; }
    if ((g & GPIO_PIN_9) == 0u) { m |= 0x08u; }
    if ((g & GPIO_PIN_10) == 0u) { m |= 0x10u; }
    return m;
}

static void capture_write_snap(uint32_t word_address, uint16_t value)
{
    IqrBbus_WrSnap *s;
    uint32_t d;
    uint32_t e;
    uint32_t g;
    if (s_wr_arm == 0u) {
        return;
    }
    if ((value != 0x00AAu) && (value != 0x0055u) &&
        (value != 0x0090u) && (value != 0x0098u)) {
        return;
    }
    if (s_wr_n >= WR_SNAP_MAX) {
        return;
    }
    s = &s_wr_snap[s_wr_n];
    d = GPIOD->IDR;
    e = GPIOE->IDR;
    g = GPIOG->IDR;
    s->word_address = word_address;
    s->pin_addr = addr_from_idr();
    s->value = value;
    s->dq_odr = dq_read_from_odr();
    s->dq_idr = dq_read_bus();
    s->idr_d = d;
    s->idr_e = e;
    s->idr_f = GPIOF->IDR;
    s->idr_g = g;
    s->idr_c = GPIOC->IDR;
    s->odr_f = GPIOF->ODR;
    s->moder_f = GPIOF->MODER;
    s->oe = ((d & GPIO_PIN_4) != 0u) ? 1u : 0u;
    s->we = ((d & GPIO_PIN_5) != 0u) ? 1u : 0u;
    s->ne = ((d & GPIO_PIN_7) != 0u) ? 1u : 0u;
    s->rst = ((g & GPIO_PIN_11) != 0u) ? 1u : 0u;
    s->ce_low = ce_low_from_idr();
    s_wr_n++;
}

uint16_t IqrBbus_ReadWord(uint32_t word_address)
{
    uint16_t v;
    uint32_t primask;
    apply_addr(word_address);
    dq_input();
    __DSB();
    wait_cy(2000u);
    primask = irq_lock();
    /* WE# high, OE# low. NE1 is left as the caller set it. */
    GPIOD->BSRR = GPIO_PIN_5 | ((uint32_t)GPIO_PIN_4 << 16);
    __DSB();
    wait_cy(8000u);
    v = dq_read_bus();
    capture_regs(v);
    GPIOD->BSRR = GPIO_PIN_4;
    __DSB();
    wait_cy(400u);
    irq_unlock(primask);
    return v;
}


void IqrBbus_SampleAddr(uint32_t word_address, uint32_t *odr_f, uint32_t *idr_f)
{
    uint32_t primask;

    primask = irq_lock();
    hold_addr_gpio();
    apply_addr(word_address);
    __DSB();
    wait_cy(2000u);
    if (odr_f != 0) {
        *odr_f = GPIOF->ODR;
    }
    if (idr_f != 0) {
        *idr_f = GPIOF->IDR;
    }
    irq_unlock(primask);
}

void IqrBbus_WriteWord(uint32_t word_address, uint16_t value)
{
    uint32_t primask;

    /* Command write cycle, WE# as the strobe:
     *   RESET# stays released (high); selected CEx stays low (not touched);
     *   OE# held high; address and data set up BEFORE WE# falls;
     *   data and address held after WE# rises; DQ returns to high-Z
     *   before any later OE# falling edge.
     * Interrupts are masked for the strobe so a GPIOD RMW (LCD) cannot
     * glitch WE#/OE#/DQ mid-cycle. PRIMASK is restored, so this nests
     * inside a longer command-burst critical section.
     */
    primask = irq_lock();

    /* Do not BSRR CE pins. Re-drive RESET# high only. */
    GPIOG->BSRR = GPIO_PIN_11;
    GPIOD->BSRR = GPIO_PIN_4 | GPIO_PIN_5; /* OE# high, WE# high */

    hold_addr_gpio();
    apply_addr(word_address);
    dq_write_bus(value);
    __DSB();
    wait_cy(2000u);

    GPIOD->BSRR = ((uint32_t)GPIO_PIN_5 << 16); /* WE# falls */
    __DSB();
    wait_cy(4000u);
    capture_write_snap(word_address, value);
    wait_cy(4000u);

    GPIOD->BSRR = GPIO_PIN_5; /* WE# rises; hold addr+data */
    __DSB();
    wait_cy(2000u);

    dq_input();
    __DSB();
    wait_cy(400u);

    irq_unlock(primask);
}

void IqrBbus_WriteWordCe(uint32_t word_address, uint16_t value, uint32_t ce_pin)
{
    uint32_t primask;

    primask = irq_lock();
    GPIOG->BSRR = GPIO_PIN_11;
    GPIOD->BSRR = GPIO_PIN_4 | ((uint32_t)GPIO_PIN_5 << 16); /* OE# high, WE# low */
    hold_addr_gpio();
    apply_addr(word_address);
    dq_write_bus(value);
    __DSB();
    wait_cy(2000u);
    GPIOG->BSRR = ce_pin; /* CE# high */
    __DSB();
    wait_cy(2000u);
    GPIOG->BSRR = ce_pin << 16; /* CE# falls */
    __DSB();
    wait_cy(8000u);
    GPIOG->BSRR = ce_pin; /* CE# rises */
    __DSB();
    wait_cy(2000u);
    GPIOD->BSRR = GPIO_PIN_5; /* WE# high */
    dq_input();
    __DSB();
    wait_cy(400u);
    irq_unlock(primask);
    if (ce_pin != 0u) {
        GPIOG->BSRR = ce_pin << 16; /* leave the selected CE low for the read */
        __DSB();
    }
}

void IqrBbus_ClearWriteSnaps(void)
{
    s_wr_n = 0u;
}

void IqrBbus_ArmWriteSnap(uint8_t on)
{
    s_wr_arm = (on != 0u) ? 1u : 0u;
}

uint8_t IqrBbus_WriteSnapCount(void)
{
    return s_wr_n;
}

void IqrBbus_WriteSnapAt(uint8_t index, IqrBbus_WrSnap *out)
{
    if (out == 0) {
        return;
    }
    if (index >= s_wr_n) {
        out->word_address = 0u;
        out->value = 0u;
        return;
    }
    *out = s_wr_snap[index];
}


uint16_t IqrBbus_LastMidDq(void)
{
    return s_mid_dq;
}

void IqrBbus_LastMid(uint8_t *oe, uint8_t *we, uint8_t *ne, uint8_t *rst,
                     uint32_t *idr_d, uint32_t *idr_e, uint32_t *idr_g)
{
    if (oe != 0) { *oe = s_mid_oe; }
    if (we != 0) { *we = s_mid_we; }
    if (ne != 0) { *ne = s_mid_ne; }
    if (rst != 0) { *rst = s_mid_rst; }
    if (idr_d != 0) { *idr_d = s_mid_d; }
    if (idr_e != 0) { *idr_e = s_mid_e; }
    if (idr_g != 0) { *idr_g = s_mid_g; }
}

void IqrBbus_LastDqRegs(uint32_t d[8], uint32_t e[8], uint16_t *dq)
{
    uint32_t i;
    if (d != 0) {
        for (i = 0u; i < 8u; i++) {
            d[i] = s_dump_d[i];
        }
    }
    if (e != 0) {
        for (i = 0u; i < 8u; i++) {
            e[i] = s_dump_e[i];
        }
    }
    if (dq != 0) {
        *dq = s_mid_dq;
    }
}
