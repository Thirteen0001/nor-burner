#include "nor_id.h"
#include "flash_bus.h"
#include "iqr_bbus.h"
#include "main.h"
#include "FreeRTOS.h"
#include "task.h"
#include <stdio.h>
#include <string.h>

/*
 * TSOP48/56 and IQ-R/Q parallel NOR. Same wiring as the old burner:
 *   FSMC: A0-A15, A19-A22 (PE3-PE6), DQ, OE#=PD4, WE#=PD5, NE1=PD7.
 *   GPIO: A16=PG12, A17=PG13, A18=PG14. CE1-CE5=PG6-PG10. RESET#=PG11.
 *   PD11/PD12/PD13 stay LCD. PG12-PG14 stay GPIO (FSMC AF there is NE4/A24/A25).
 * FX5U must call NorId_ReleaseBus() and must not enter this path.
 */

#define BUS_SETUP_CYC  336u /* 2 us at 168 MHz; chip tACC is 90 ns */
#define BUS_PULSE_CYC  168u /* 1 us at 168 MHz */

/* GPIOD DQ: pins 0, 1, 8, 9, 10, 14, 15. */
#define PD_DQ_MODER_MASK  0xF03F000Fu
#define PD_DQ_MODER_OUT   0x50150005u
/* GPIOE DQ: pins 7..15, mode 01. */
#define PE_DQ_MODER_MASK  0xFFFFC000u
#define PE_DQ_MODER_OUT   0x55554000u

#define ADDR_F_MASK (GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15)
#define ADDR_G_MASK (GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14)
#define ADDR_E_MASK (GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_6)
#define DQ_D_MASK   (GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_14 | GPIO_PIN_15)
#define DQ_E_MASK   (GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15)

static nor_id_info_t s_last;
static nor_verify_result_t s_verify;
static uint8_t s_fsmc_ready;
static uint8_t s_dq_out;
static uint32_t s_ce_pin;
/* Per CE, 1 = 0x555/0x2AA, 2 = 0xAAA/0x555. Same two profiles as the old probe. */
static uint8_t s_ce_profile[5];

static void set_reason(nor_id_info_t *info, const char *msg)
{
	size_t i;
	if (info == NULL || msg == NULL) {
		return;
	}
	for (i = 0; i < sizeof(info->reason) - 1U && msg[i] != '\0'; i++) {
		info->reason[i] = msg[i];
	}
	info->reason[i] = '\0';
}

static void vset_reason(nor_verify_result_t *v, const char *msg)
{
	size_t i;
	if (v == NULL || msg == NULL) {
		return;
	}
	for (i = 0; i < sizeof(v->reason) - 1U && msg[i] != '\0'; i++) {
		v->reason[i] = msg[i];
	}
	v->reason[i] = '\0';
}

static void bus_wait(uint32_t cycles)
{
	uint32_t start = DWT->CYCCNT;
	uint32_t guard = cycles * 4U + 16U;

	while ((DWT->CYCCNT - start) < cycles) {
		if (guard-- == 0U) {
			break;
		}
	}
}

static void gpio_mask_out(GPIO_TypeDef *port, uint32_t pinmask)
{
	uint32_t pin;
	uint32_t moder = port->MODER;
	uint32_t ospeed = port->OSPEEDR;
	uint32_t pupd = port->PUPDR;
	uint32_t afr0 = port->AFR[0];
	uint32_t afr1 = port->AFR[1];

	for (pin = 0U; pin < 16U; pin++) {
		uint32_t shift;
		if ((pinmask & (1UL << pin)) == 0U) {
			continue;
		}
		shift = pin * 2U;
		moder = (moder & ~(3UL << shift)) | (1UL << shift);
		ospeed |= (3UL << shift);
		pupd &= ~(3UL << shift);
		port->OTYPER &= ~(1UL << pin);
		if (pin < 8U) {
			afr0 &= ~(0xFUL << (pin * 4U));
		} else {
			afr1 &= ~(0xFUL << ((pin - 8U) * 4U));
		}
	}
	port->AFR[0] = afr0;
	port->AFR[1] = afr1;
	port->OSPEEDR = ospeed;
	port->PUPDR = pupd;
	port->MODER = moder;
}

static void gpio_mask_in(GPIO_TypeDef *port, uint32_t pinmask)
{
	uint32_t pin;
	uint32_t moder = port->MODER;
	uint32_t pupd = port->PUPDR;
	uint32_t afr0 = port->AFR[0];
	uint32_t afr1 = port->AFR[1];

	for (pin = 0U; pin < 16U; pin++) {
		if ((pinmask & (1UL << pin)) == 0U) {
			continue;
		}
		moder &= ~(3UL << (pin * 2U));
		pupd &= ~(3UL << (pin * 2U));
		if (pin < 8U) {
			afr0 &= ~(0xFUL << (pin * 4U));
		} else {
			afr1 &= ~(0xFUL << ((pin - 8U) * 4U));
		}
	}
	port->AFR[0] = afr0;
	port->AFR[1] = afr1;
	port->PUPDR = pupd;
	port->MODER = moder;
}

#define NOR_A16_PIN  GPIO_PIN_12
#define NOR_A17_PIN  GPIO_PIN_13
#define NOR_A18_PIN  GPIO_PIN_14
#define NOR_A16_A18  (NOR_A16_PIN | NOR_A17_PIN | NOR_A18_PIN)
#define NOR_WORD_A16_A18_MASK  (0x7UL << 16)

static volatile uint16_t *const s_fsmc = (volatile uint16_t *)0x60000000UL;
static uint32_t s_high_addr = 0xFFFFFFFFUL;

static void fsmc_pin(GPIO_TypeDef *port, uint16_t pins)
{
	GPIO_InitTypeDef gpio = {0};

	gpio.Pin = pins;
	gpio.Mode = GPIO_MODE_AF_PP;
	gpio.Pull = GPIO_NOPULL;
	gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
	gpio.Alternate = GPIO_AF12_FSMC;
	HAL_GPIO_Init(port, &gpio);
}

static void apply_high_addr(uint32_t word_addr)
{
	uint32_t high = (word_addr >> 16) & 7UL;
	uint32_t bsrr;

	if (high == s_high_addr) {
		return;
	}
	s_high_addr = high;
	bsrr = ((high & 1UL) != 0UL) ? NOR_A16_PIN : ((uint32_t)NOR_A16_PIN << 16);
	bsrr |= ((high & 2UL) != 0UL) ? NOR_A17_PIN : ((uint32_t)NOR_A17_PIN << 16);
	bsrr |= ((high & 4UL) != 0UL) ? NOR_A18_PIN : ((uint32_t)NOR_A18_PIN << 16);
	GPIOG->BSRR = bsrr;
	__DSB();
	/*
	 * S29GL 在页模式里会在访问一开始锁存全部地址。PG12–PG14 比 FSMC
	 * 地址晚一点稳定时，第一次读会落到上一个 128KB 块。留出约 1us。
	 */
	for (bsrr = 0U; bsrr < 168U; bsrr++) {
		__NOP();
	}
}

static void fsmc_quiesce(void)
{
	__HAL_RCC_FSMC_CLK_ENABLE();
	FSMC_Bank1->BTCR[0] = 0U;
	__DSB();
	__HAL_RCC_FSMC_FORCE_RESET();
	__DSB();
	s_fsmc_ready = 0U;
	s_high_addr = 0xFFFFFFFFUL;
}

static void dq_as_input(void)
{
	if (s_dq_out == 0U) {
		return;
	}
	GPIOD->MODER &= ~PD_DQ_MODER_MASK;
	GPIOE->MODER &= ~PE_DQ_MODER_MASK;
	s_dq_out = 0U;
}

static void dq_drive(uint16_t value)
{
	uint32_t d_set = 0U;
	uint32_t d_rst = 0U;
	uint32_t e_set = 0U;
	uint32_t e_rst = 0U;

	d_set |= ((value & 0x0001U) != 0U) ? GPIO_PIN_14 : 0U;
	d_rst |= ((value & 0x0001U) == 0U) ? GPIO_PIN_14 : 0U;
	d_set |= ((value & 0x0002U) != 0U) ? GPIO_PIN_15 : 0U;
	d_rst |= ((value & 0x0002U) == 0U) ? GPIO_PIN_15 : 0U;
	d_set |= ((value & 0x0004U) != 0U) ? GPIO_PIN_0 : 0U;
	d_rst |= ((value & 0x0004U) == 0U) ? GPIO_PIN_0 : 0U;
	d_set |= ((value & 0x0008U) != 0U) ? GPIO_PIN_1 : 0U;
	d_rst |= ((value & 0x0008U) == 0U) ? GPIO_PIN_1 : 0U;
	d_set |= ((value & 0x2000U) != 0U) ? GPIO_PIN_8 : 0U;
	d_rst |= ((value & 0x2000U) == 0U) ? GPIO_PIN_8 : 0U;
	d_set |= ((value & 0x4000U) != 0U) ? GPIO_PIN_9 : 0U;
	d_rst |= ((value & 0x4000U) == 0U) ? GPIO_PIN_9 : 0U;
	d_set |= ((value & 0x8000U) != 0U) ? GPIO_PIN_10 : 0U;
	d_rst |= ((value & 0x8000U) == 0U) ? GPIO_PIN_10 : 0U;

	e_set |= ((value & 0x0010U) != 0U) ? GPIO_PIN_7 : 0U;
	e_rst |= ((value & 0x0010U) == 0U) ? GPIO_PIN_7 : 0U;
	e_set |= ((value & 0x0020U) != 0U) ? GPIO_PIN_8 : 0U;
	e_rst |= ((value & 0x0020U) == 0U) ? GPIO_PIN_8 : 0U;
	e_set |= ((value & 0x0040U) != 0U) ? GPIO_PIN_9 : 0U;
	e_rst |= ((value & 0x0040U) == 0U) ? GPIO_PIN_9 : 0U;
	e_set |= ((value & 0x0080U) != 0U) ? GPIO_PIN_10 : 0U;
	e_rst |= ((value & 0x0080U) == 0U) ? GPIO_PIN_10 : 0U;
	e_set |= ((value & 0x0100U) != 0U) ? GPIO_PIN_11 : 0U;
	e_rst |= ((value & 0x0100U) == 0U) ? GPIO_PIN_11 : 0U;
	e_set |= ((value & 0x0200U) != 0U) ? GPIO_PIN_12 : 0U;
	e_rst |= ((value & 0x0200U) == 0U) ? GPIO_PIN_12 : 0U;
	e_set |= ((value & 0x0400U) != 0U) ? GPIO_PIN_13 : 0U;
	e_rst |= ((value & 0x0400U) == 0U) ? GPIO_PIN_13 : 0U;
	e_set |= ((value & 0x0800U) != 0U) ? GPIO_PIN_14 : 0U;
	e_rst |= ((value & 0x0800U) == 0U) ? GPIO_PIN_14 : 0U;
	e_set |= ((value & 0x1000U) != 0U) ? GPIO_PIN_15 : 0U;
	e_rst |= ((value & 0x1000U) == 0U) ? GPIO_PIN_15 : 0U;

	GPIOD->BSRR = d_set | (d_rst << 16);
	GPIOE->BSRR = e_set | (e_rst << 16);
	if (s_dq_out == 0U) {
		GPIOD->MODER = (GPIOD->MODER & ~PD_DQ_MODER_MASK) | PD_DQ_MODER_OUT;
		GPIOE->MODER = (GPIOE->MODER & ~PE_DQ_MODER_MASK) | PE_DQ_MODER_OUT;
		s_dq_out = 1U;
	}
}

static uint16_t dq_sample(void)
{
	uint32_t d = GPIOD->IDR;
	uint32_t e = GPIOE->IDR;
	uint16_t v = 0U;

	v |= ((d & GPIO_PIN_14) != 0U) ? 0x0001U : 0U;
	v |= ((d & GPIO_PIN_15) != 0U) ? 0x0002U : 0U;
	v |= ((d & GPIO_PIN_0) != 0U) ? 0x0004U : 0U;
	v |= ((d & GPIO_PIN_1) != 0U) ? 0x0008U : 0U;
	v |= ((e & GPIO_PIN_7) != 0U) ? 0x0010U : 0U;
	v |= ((e & GPIO_PIN_8) != 0U) ? 0x0020U : 0U;
	v |= ((e & GPIO_PIN_9) != 0U) ? 0x0040U : 0U;
	v |= ((e & GPIO_PIN_10) != 0U) ? 0x0080U : 0U;
	v |= ((e & GPIO_PIN_11) != 0U) ? 0x0100U : 0U;
	v |= ((e & GPIO_PIN_12) != 0U) ? 0x0200U : 0U;
	v |= ((e & GPIO_PIN_13) != 0U) ? 0x0400U : 0U;
	v |= ((e & GPIO_PIN_14) != 0U) ? 0x0800U : 0U;
	v |= ((e & GPIO_PIN_15) != 0U) ? 0x1000U : 0U;
	v |= ((d & GPIO_PIN_8) != 0U) ? 0x2000U : 0U;
	v |= ((d & GPIO_PIN_9) != 0U) ? 0x4000U : 0U;
	v |= ((d & GPIO_PIN_10) != 0U) ? 0x8000U : 0U;
	return v;
}

static void apply_addr(uint32_t word_address)
{
	uint32_t a = word_address & 0x7FFFFFU;
	uint32_t lo = a & 0x3FU;
	uint32_t a6 = (a >> 6) & 0x0FU;
	uint32_t f_set = lo | (a6 << 12);
	uint32_t f_rst = (0x3FU ^ lo) | ((0x0FU ^ a6) << 12);
	uint32_t a10 = (a >> 10) & 0x3FU;
	uint32_t g_set = a10;
	uint32_t g_rst = 0x3FU ^ a10;
	uint32_t a19 = (a >> 19) & 0x0FU;
	uint32_t e_set = a19 << 3;
	uint32_t e_rst = (0x0FU ^ a19) << 3;

	if ((a & (1UL << 16)) != 0U) {
		g_set |= GPIO_PIN_12;
	} else {
		g_rst |= GPIO_PIN_12;
	}
	if ((a & (1UL << 17)) != 0U) {
		g_set |= GPIO_PIN_13;
	} else {
		g_rst |= GPIO_PIN_13;
	}
	if ((a & (1UL << 18)) != 0U) {
		g_set |= GPIO_PIN_14;
	} else {
		g_rst |= GPIO_PIN_14;
	}
	GPIOF->BSRR = f_set | (f_rst << 16);
	GPIOG->BSRR = g_set | (g_rst << 16);
	GPIOE->BSRR = e_set | (e_rst << 16);
	if ((a & (1UL << 14)) != 0U && (GPIOG->IDR & GPIO_PIN_4) == 0U) {
		static uint8_t n;
		gpio_mask_out(GPIOG, ADDR_G_MASK);
		GPIOG->BSRR = g_set | (g_rst << 16);
		if (n < 4U) {
			n++;
			printf("[nor] A14 low odr=%04lX moder=%08lX idr=%04lX\r\n",
				(unsigned long)(GPIOG->ODR & 0xFFFFU),
				(unsigned long)GPIOG->MODER,
				(unsigned long)(GPIOG->IDR & 0xFFFFU));
		}
	}
}

static void gpio_settle(GPIO_TypeDef *port)
{
	__DSB();
	(void)port->ODR;
	__DSB();
}

static void nor_ce_off(void)
{
	GPIOG->BSRR = GPIO_PIN_6 | GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10;
	gpio_settle(GPIOG);
}

static void nor_ce_on(uint8_t ce)
{
	nor_ce_off();
	if (ce == 1U) {
		s_ce_pin = GPIO_PIN_6;
	} else if (ce == 2U) {
		s_ce_pin = GPIO_PIN_7;
	} else if (ce == 3U) {
		s_ce_pin = GPIO_PIN_8;
	} else if (ce == 4U) {
		s_ce_pin = GPIO_PIN_9;
	} else if (ce == 5U) {
		s_ce_pin = GPIO_PIN_10;
	} else {
		s_ce_pin = 0U;
	}
	if (s_ce_pin != 0U) {
		GPIOG->BSRR = (uint32_t)s_ce_pin << 16;
		gpio_settle(GPIOG);
	}
}

static void ce_level(uint32_t low)
{
	if (s_ce_pin == 0U) {
		return;
	}
	if (low != 0U) {
		GPIOG->BSRR = s_ce_pin << 16;
	} else {
		GPIOG->BSRR = s_ce_pin;
	}
	gpio_settle(GPIOG);
}

static void nor_hw_reset(void)
{
	nor_ce_off();
	GPIOG->BSRR = (uint32_t)GPIO_PIN_11 << 16; /* RST low */
	bus_wait(168U * 1000U);
	GPIOG->BSRR = GPIO_PIN_11; /* RST high */
	bus_wait(168U * 200U);
}

uint16_t NorBus_ReadWord(uint32_t word_addr)
{
	apply_high_addr(word_addr);
	return s_fsmc[word_addr & ~NOR_WORD_A16_A18_MASK];
}

void NorBus_WriteWord(uint32_t word_addr, uint16_t data)
{
	apply_high_addr(word_addr);
	s_fsmc[word_addr & ~NOR_WORD_A16_A18_MASK] = data;
	__DSB();
}

static uint16_t nor_read_held(uint32_t word_addr)
{
	return NorBus_ReadWord(word_addr);
}

static void nor_write_held(uint32_t word_addr, uint16_t data)
{
	NorBus_WriteWord(word_addr, data);
}

static uint16_t nor_read(uint32_t word_addr, uint8_t ce)
{
	uint16_t v;
	nor_ce_on(ce);
	v = nor_read_held(word_addr);
	nor_ce_off();
	return v;
}

static void nor_write(uint32_t word_addr, uint16_t data, uint8_t ce)
{
	nor_ce_on(ce);
	nor_write_held(word_addr, data);
	nor_ce_off();
}

static void nor_reset(uint8_t ce)
{
	nor_write(0x0000U, 0x00F0U, ce);
}

static void nor_cmd_lock(void)
{
	taskENTER_CRITICAL();
}

static void nor_cmd_unlock(void)
{
	taskEXIT_CRITICAL();
}

static uint8_t nor_profile_of(uint8_t ce)
{
	if (ce >= 1U && ce <= 5U && s_ce_profile[ce - 1U] == 2U) {
		return 2U;
	}
	return 1U;
}

static void nor_profile_unlock(uint8_t profile)
{
	if (profile == 2U) {
		nor_write_held(0x0AAAU, 0x00AAU);
		nor_write_held(0x0555U, 0x0055U);
	} else {
		nor_write_held(0x0555U, 0x00AAU);
		nor_write_held(0x02AAU, 0x0055U);
	}
}

static uint32_t nor_profile_cmd(uint8_t profile)
{
	return (profile == 2U) ? 0x0AAAU : 0x0555U;
}

static uint32_t nor_profile_cfi(uint8_t profile)
{
	return (profile == 2U) ? 0x00AAU : 0x0055U;
}

static int nor_cfi_qry(const nor_id_info_t *info)
{
	return ((info->cfi_q & 0xFFU) == (uint16_t)'Q' &&
		(info->cfi_r & 0xFFU) == (uint16_t)'R' &&
		(info->cfi_y & 0xFFU) == (uint16_t)'Y') ? 1 : 0;
}

static void nor_read_geometry(nor_id_info_t *info)
{
	uint16_t size_exp = nor_read_held(0x0027U) & 0xFFU;
	uint16_t zs_l = nor_read_held(0x002FU) & 0xFFU;
	uint16_t zs_h = nor_read_held(0x0030U) & 0xFFU;
	uint32_t blk;

	if (size_exp > 0U && size_exp < 32U) {
		info->size_bytes = (1UL << size_exp);
	} else {
		info->size_bytes = 0U;
	}
	blk = ((uint32_t)zs_l | ((uint32_t)zs_h << 8)) * 256UL;
	if (blk == 0U) {
		blk = 128UL * 1024UL;
	}
	info->erase_bytes = blk;
}

void NorId_ReleaseBus(void)
{
	GPIO_InitTypeDef gpio = {0};

	fsmc_quiesce();
	gpio.Mode = GPIO_MODE_INPUT;
	gpio.Pull = GPIO_NOPULL;
	gpio.Speed = GPIO_SPEED_FREQ_LOW;
	gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_7 |
		GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_14 | GPIO_PIN_15;
	HAL_GPIO_Init(GPIOD, &gpio);
	gpio.Pin = GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_6 | GPIO_PIN_7 |
		GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12 |
		GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
	HAL_GPIO_Init(GPIOE, &gpio);
	gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 |
		GPIO_PIN_5 | GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
	HAL_GPIO_Init(GPIOF, &gpio);
	gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5;
	HAL_GPIO_Init(GPIOG, &gpio);
}

void NorId_InitPins(void)
{
	__HAL_RCC_GPIOD_CLK_ENABLE();
	__HAL_RCC_GPIOE_CLK_ENABLE();
	__HAL_RCC_GPIOF_CLK_ENABLE();
	__HAL_RCC_GPIOG_CLK_ENABLE();
	__HAL_RCC_FSMC_CLK_ENABLE();
	__HAL_RCC_FSMC_RELEASE_RESET();

	/* CE and A16-A18 are GPIO. RESET# starts low, same as the old bus. */
	FlashBus_InitSafePins();
	FlashBus_DeselectAll();

	/* PD11/PD12/PD13 stay LCD, not FSMC A16/A17/A18. */
	fsmc_pin(GPIOD, GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_7 |
		GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_14 | GPIO_PIN_15);
	fsmc_pin(GPIOE, GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_6 |
		GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 |
		GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15);
	fsmc_pin(GPIOF, GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 |
		GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_12 | GPIO_PIN_13 |
		GPIO_PIN_14 | GPIO_PIN_15);
	fsmc_pin(GPIOG, GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 |
		GPIO_PIN_4 | GPIO_PIN_5);

	s_high_addr = 0xFFFFFFFFUL;
	HAL_GPIO_WritePin(GPIOG, NOR_A16_A18, GPIO_PIN_RESET);

	FSMC_Bank1->BTCR[0] = 0x00005059U;
	FSMC_Bank1->BTCR[1] = 0x0FFFFFFFU;
	FSMC_Bank1E->BWTR[0] = 0x0FFFFFFFU;
	__DSB();

	nor_hw_reset();
	s_fsmc_ready = 1U;
}

static void gpio_finish_ok(uint8_t ce, nor_id_info_t *info, const char *why)
{
	if (ce >= 1U && ce <= 5U) {
		s_ce_profile[ce - 1U] = 1U;
	}
	set_reason(info, why);
	IqrBbus_SetNe1(1U);
	IqrBbus_Leave();
}

static void gpio_read_id(nor_id_info_t *info)
{
	uint16_t size_exp;
	uint16_t zs_l;
	uint16_t zs_h;
	uint32_t blk;
	uint16_t r0;
	uint16_t r1;

	info->cfi_q = IqrBbus_ReadWord(0x0010U);
	info->cfi_r = IqrBbus_ReadWord(0x0011U);
	info->cfi_y = IqrBbus_ReadWord(0x0012U);
	if (nor_cfi_qry(info) != 0) {
		size_exp = IqrBbus_ReadWord(0x0027U) & 0xFFU;
		zs_l = IqrBbus_ReadWord(0x002FU) & 0xFFU;
		zs_h = IqrBbus_ReadWord(0x0030U) & 0xFFU;
		if (size_exp > 0U && size_exp < 32U) {
			info->size_bytes = (1UL << size_exp);
		}
		blk = ((uint32_t)zs_l | ((uint32_t)zs_h << 8)) * 256UL;
		info->erase_bytes = (blk == 0U) ? (128UL * 1024UL) : blk;
	}
	IqrBbus_WriteWord(0x0000U, 0x00F0U);
	HAL_Delay(1);
	IqrBbus_WriteWord(0x0555U, 0x00AAU);
	IqrBbus_WriteWord(0x02AAU, 0x0055U);
	IqrBbus_WriteWord(0x0555U, 0x0090U);
	HAL_Delay(1);
	info->manuf = IqrBbus_ReadWord(0x0000U);
	info->device = IqrBbus_ReadWord(0x0001U);
	r0 = IqrBbus_ReadWord(0x000EU);
	r1 = IqrBbus_ReadWord(0x000FU);
	info->device_ext = (uint16_t)((r0 << 8) | (r1 & 0xFFU));
	IqrBbus_WriteWord(0x0000U, 0x00F0U);
}

static nor_id_result_t fsmc_autoselect(uint8_t ce, nor_id_info_t *info)
{
	uint8_t profile;

	nor_ce_on(ce);
	for (profile = 1U; profile <= 2U; profile++) {
		nor_cmd_lock();
		nor_write_held(0x0000U, 0x00F0U);
		nor_write_held(nor_profile_cfi(profile), 0x0098U);
		info->cfi_q = nor_read_held(0x0010U);
		info->cfi_r = nor_read_held(0x0011U);
		info->cfi_y = nor_read_held(0x0012U);
		if (nor_cfi_qry(info) != 0) {
			nor_read_geometry(info);
		}
		nor_write_held(0x0000U, 0x00F0U);
		nor_profile_unlock(profile);
		nor_write_held(nor_profile_cmd(profile), 0x0090U);
		info->manuf = nor_read_held(0x0000U);
		info->device = nor_read_held(0x0001U);
		info->device_ext = nor_read_held(0x000EU);
		nor_write_held(0x0000U, 0x00F0U);
		nor_cmd_unlock();
		printf("[nor] CE%u P%u manuf=%04X dev=%04X ext=%04X CFI=%04X %04X %04X\r\n",
			(unsigned)ce, (unsigned)profile, info->manuf, info->device,
			info->device_ext, info->cfi_q, info->cfi_r, info->cfi_y);
		if (nor_cfi_qry(info) != 0 &&
			(info->manuf == 0x0001U || info->manuf == 0x00C2U)) {
			if (ce >= 1U && ce <= 5U) {
				s_ce_profile[ce - 1U] = profile;
			}
			set_reason(info, "CFI QRY + FSMC OK");
			nor_ce_off();
			return NOR_ID_RESULT_OK;
		}
	}
	nor_ce_off();
	return NOR_ID_RESULT_FAIL;
}

/* GPIO command write. Read / ID only. */
static nor_id_result_t gpio_autoselect(uint8_t ce, nor_id_info_t *info)
{
	IqrBbus_Enter();
	nor_ce_on(ce);
	GPIOG->BSRR = GPIO_PIN_11;
	IqrBbus_SetNe1(0U);

	IqrBbus_WriteWord(0x0000U, 0x00F0U);
	IqrBbus_WriteWord(0x0055U, 0x0098U);
	info->cfi_q = IqrBbus_ReadWord(0x0010U);
	info->cfi_r = IqrBbus_ReadWord(0x0011U);
	info->cfi_y = IqrBbus_ReadWord(0x0012U);
	IqrBbus_WriteWord(0x0000U, 0x00F0U);
	IqrBbus_WriteWord(0x0555U, 0x00AAU);
	IqrBbus_WriteWord(0x02AAU, 0x0055U);
	IqrBbus_WriteWord(0x0555U, 0x0090U);
	info->manuf = IqrBbus_ReadWord(0x0000U);
	info->device = IqrBbus_ReadWord(0x0001U);
	info->device_ext = IqrBbus_ReadWord(0x000EU);
	IqrBbus_WriteWord(0x0000U, 0x00F0U);
	if (nor_cfi_qry(info) != 0 && (info->manuf == 0x0001U || info->manuf == 0x00C2U)) {
		gpio_read_id(info);
		gpio_finish_ok(ce, info, "CFI QRY + GPIO WE OK");
		return NOR_ID_RESULT_OK;
	}

	IqrBbus_SetNe1(1U);
	IqrBbus_Leave();
	nor_ce_on(ce);
	return NOR_ID_RESULT_FAIL;
}

static nor_id_result_t probe_one_ce(uint8_t ce, nor_id_info_t *info)
{
	uint16_t a0;
	uint16_t a1;
	uint16_t a2;
	uint16_t a3;

	info->ce_used = ce;
	nor_ce_on(ce);
	a0 = nor_read_held(0x0000U);
	a1 = nor_read_held(0x0001U);
	a2 = nor_read_held(0x0002U);
	a3 = nor_read_held(0x0003U);
	printf("[nor] CE%u array %04X %04X %04X %04X\r\n",
		(unsigned)ce, a0, a1, a2, a3);
	/* An erased NOR is FFFF at the start. ID comes from CFI, not the array. */
	nor_ce_off();
	if (fsmc_autoselect(ce, info) == NOR_ID_RESULT_OK) {
		nor_ce_off();
		return NOR_ID_RESULT_OK;
	}
	/* An empty socket reads FFFF. The GPIO fallback releases FSMC and
	 * makes the next slot look absent, so skip it when nothing is driving DQ. */
	if (!(a0 == 0xFFFFU && a1 == 0xFFFFU && a2 == 0xFFFFU && a3 == 0xFFFFU) &&
		gpio_autoselect(ce, info) == NOR_ID_RESULT_OK) {
		nor_ce_off();
		return NOR_ID_RESULT_OK;
	}
	if (a0 == 0xFFFFU && a1 == 0xFFFFU && a2 == 0xFFFFU && a3 == 0xFFFFU) {
		info->manuf = 0xFFFFU;
		info->device = 0xFFFFU;
		set_reason(info, "DQ float 0xFFFF (no chip / CE / VIO?)");
	} else {
		set_reason(info, "ID unrecognizable");
	}
	nor_ce_off();
	return NOR_ID_RESULT_FAIL;
}

nor_id_result_t NorId_Probe(nor_id_info_t *out)
{
	nor_id_info_t info;
	nor_id_result_t st;

	memset(&info, 0, sizeof(info));
	NorId_InitPins();

	{
		static const uint8_t ces[5] = { 1U, 2U, 4U, 3U, 5U };
		nor_id_info_t found;
		uint8_t n;
		uint8_t got = 0U;
		st = NOR_ID_RESULT_FAIL;
		memset(&found, 0, sizeof(found));
		for (n = 0U; n < 5U; n++) {
			st = probe_one_ce(ces[n], &info);
			if (st == NOR_ID_RESULT_OK) {
				if (got == 0U) {
					found = info;
					got = 1U;
				}
				printf("[nor] CE%u ok (%s)\r\n", (unsigned)ces[n], info.reason);
			} else {
				printf("[nor] CE%u fail (%s)\r\n", (unsigned)ces[n], info.reason);
			}
		}
		if (got != 0U) {
			info = found;
			st = NOR_ID_RESULT_OK;
		}
	}

	info.result = st;
	s_last = info;
	if (out != NULL) {
		*out = info;
	}
	printf("[nor] result=%d ce=%u reason=%s\r\n",
		(int)st, (unsigned)info.ce_used, info.reason);
	return st;
}

static nor_id_info_t s_slot_cache[5];
static uint8_t s_cache_valid;
static uint32_t s_cache_tick;

/* One pin init, then CE1 CE2 CE4 CE3 CE5. Re-init before every slot
 * made CE4 read FFFF after the empty slot released the FSMC. */
static void nor_fill_cache(void)
{
	static const uint8_t ces[5] = { 1U, 2U, 4U, 3U, 5U };
	uint8_t n;

	memset(s_slot_cache, 0, sizeof(s_slot_cache));
	NorId_InitPins();
	for (n = 0U; n < 5U; n++) {
		nor_id_info_t info;
		uint8_t ce = ces[n];

		memset(&info, 0, sizeof(info));
		info.result = (nor_id_result_t)probe_one_ce(ce, &info);
		s_slot_cache[ce - 1U] = info;
	}
	nor_ce_off();
	s_cache_valid = 1U;
	s_cache_tick = HAL_GetTick();
}

nor_id_result_t NorId_ProbeSlot(uint8_t slot, nor_id_info_t *out)
{
	nor_id_info_t info;

	memset(&info, 0, sizeof(info));
	if (slot < 1U || slot > 5U) {
		set_reason(&info, "bad slot");
		info.result = NOR_ID_RESULT_FAIL;
		if (out != NULL) {
			*out = info;
		}
		return NOR_ID_RESULT_FAIL;
	}
	if (s_cache_valid == 0U || slot == 1U ||
		(HAL_GetTick() - s_cache_tick) > 2000U) {
		nor_fill_cache();
	}
	info = s_slot_cache[slot - 1U];
	s_last = info;
	if (out != NULL) {
		*out = info;
	}
	return info.result;
}

const nor_id_info_t *NorId_Last(void)
{
	return &s_last;
}

void NorId_Forget(void)
{
	memset(&s_last, 0, sizeof(s_last));
	s_last.result = NOR_ID_RESULT_FAIL;
	s_cache_valid = 0U;
}

nor_id_result_t NorId_Check(void)
{
	uint16_t m;
	uint16_t d;
	uint8_t ce;

	if (s_last.result != NOR_ID_RESULT_OK || s_last.ce_used == 0U || s_last.size_bytes == 0U) {
		return NorId_Probe(NULL);
	}
	ce = s_last.ce_used;
	nor_ce_on(ce);
	nor_write_held(0x0000U, 0x00F0U);
	nor_cmd_lock();
	nor_profile_unlock(nor_profile_of(ce));
	nor_write_held(nor_profile_cmd(nor_profile_of(ce)), 0x0090U);
	nor_cmd_unlock();
	HAL_Delay(1);
	m = nor_read_held(0x0000U);
	d = nor_read_held(0x0001U);
	nor_write_held(0x0000U, 0x00F0U);
	nor_ce_off();
	if ((m == 0xFFFFU && d == 0xFFFFU) || m != s_last.manuf || d != s_last.device) {
		NorId_Forget();
		return NOR_ID_RESULT_FAIL;
	}
	return NOR_ID_RESULT_OK;
}

/* Elapsed milliseconds of the last erase or program, or an error code. */
volatile uint32_t g_nor_dbg;

/* 128 KB sector, word address. */
#define NOR_SECTOR_WORDS 0x10000U

static void issue_sector_erase(uint32_t word_addr)
{
	nor_cmd_lock();
	nor_write_held(0x0555U, 0x00AAU);
	nor_write_held(0x02AAU, 0x0055U);
	nor_write_held(0x0555U, 0x0080U);
	nor_write_held(0x0555U, 0x00AAU);
	nor_write_held(0x02AAU, 0x0055U);
	nor_write_held(word_addr, 0x0030U);
	nor_cmd_unlock();
	bus_wait(168U * 100U);
}

/* FFFE and F0 are the command echo. A stored word still reads back after F0. */
static int echo_word(uint16_t v)
{
	return v == 0xFFFEU || v == 0x00F0U;
}

static int word_has_data(uint32_t word_addr)
{
	uint16_t v = nor_read_held(word_addr);

	/* Another F0 here makes the next word read back the command. */
	if (v == 0xFFFFU || echo_word(v) != 0) {
		return 0;
	}
	v = nor_read_held(word_addr);
	return v != 0xFFFFU && echo_word(v) == 0;
}

static int finish_erase(uint32_t word_addr, uint32_t elapsed)
{
	g_nor_dbg = elapsed;
	nor_write_held(0x0000U, 0x00F0U);
	(void)nor_read_held(word_addr);
	(void)nor_read_held(word_addr);
	nor_ce_off();
	return 0;
}

static int sector_has_data(uint32_t word_addr, uint16_t *stuck, uint32_t *at)
{
	uint32_t base = word_addr & ~(NOR_SECTOR_WORDS - 1U);
	uint32_t i;

	nor_write_held(0x0000U, 0x00F0U);
	(void)nor_read_held(base);
	(void)nor_read_held(base);
	for (i = 0U; i < NOR_SECTOR_WORDS; i++) {
		if (word_has_data(base + i) != 0) {
			*stuck = nor_read_held(base + i);
			*at = (base + i) << 1;
			return 1;
		}
	}
	return 0;
}

/* CE low while A16–A18 change makes S29 latch the previous address. */
static void nor_ce_reselect(uint8_t ce, uint32_t word_addr)
{
	nor_ce_off();
	apply_high_addr(word_addr);
	nor_ce_on(ce);
}

/* Status reads while CE stays low can echo FFFE. Array data is read after F0. */
static int sector_array_blank(uint8_t ce, uint32_t sector, uint16_t *got)
{
	uint16_t a;
	uint16_t b;

	nor_ce_reselect(ce, sector);
	nor_write_held(sector, 0x00F0U);
	nor_ce_reselect(ce, sector);
	a = nor_read_held(sector);
	b = nor_read_held(sector);
	*got = b;
	return (a == 0xFFFFU && b == 0xFFFFU) ? 1 : 0;
}

static int sector_erase_once(uint32_t word_addr, uint8_t ce, uint16_t *stuck, uint32_t *at)
{
	uint32_t sector = word_addr & ~(NOR_SECTOR_WORDS - 1U);
	uint32_t t0;
	uint16_t prev;
	uint16_t v;
	uint8_t profile = nor_profile_of(ce);

	nor_ce_on(ce);
	nor_profile_unlock(profile);
	nor_write_held(nor_profile_cmd(profile), 0x0080U);
	nor_profile_unlock(profile);
	nor_ce_reselect(ce, sector);
	nor_write_held(sector, 0x0030U);
	prev = nor_read_held(sector);
	t0 = HAL_GetTick();
	while ((HAL_GetTick() - t0) < 10000U) {
		uint32_t elapsed = HAL_GetTick() - t0;

		v = nor_read_held(sector);
		/* DQ6 toggles, and DQ7 stays 0, until the erase finishes. */
		if (v != prev || (v & 0x0080U) == 0U) {
			prev = v;
			continue;
		}
		/* The first samples are the command echo. Wait until that window passes. */
		if (elapsed < 2U) {
			prev = v;
			continue;
		}
		if (sector_array_blank(ce, sector, &v) != 0) {
			g_nor_dbg = elapsed;
			nor_ce_off();
			return 0;
		}
		*stuck = v;
		*at = sector << 1;
		nor_ce_off();
		return -1;
	}
	*stuck = prev;
	*at = sector << 1;
	(void)sector_array_blank(ce, sector, stuck);
	nor_ce_off();
	return -1;
}

static int sector_erase(uint32_t word_addr, uint8_t ce)
{
	uint16_t stuck = 0U;
	uint32_t at = 0U;

	if (sector_erase_once(word_addr, ce, &stuck, &at) == 0) {
		return 0;
	}
	printf("[nor] erase data=0x%04X at 0x%08X\r\n", stuck, (unsigned)at);
	return -1;
}

static int program_word_once(uint32_t word_addr, uint16_t data, uint8_t ce)
{
	uint32_t t0;

	if (nor_read_held(word_addr) == data) {
		return 0;
	}
	nor_profile_unlock(nor_profile_of(ce));
	nor_write_held(nor_profile_cmd(nor_profile_of(ce)), 0x00A0U);
	nor_write_held(word_addr, data);
	t0 = HAL_GetTick();
	while ((HAL_GetTick() - t0) < 50U) {
		if (nor_read_held(word_addr) == data) {
			return 0;
		}
	}
	return -1;
}

static int program_word(uint32_t word_addr, uint16_t data, uint8_t ce)
{
	uint16_t v;

	if (program_word_once(word_addr, data, ce) == 0) {
		return 0;
	}
	v = nor_read_held(word_addr);
	printf("[nor] program data=0x%04X at 0x%08X got=0x%04X\r\n",
		data, (unsigned)(word_addr << 1), v);
	return -1;
}

int NorId_Read(uint8_t ce, uint32_t byte_addr, uint8_t *buf, uint32_t len)
{
	uint32_t i;

	if (buf == NULL || ce == 0U || (byte_addr & 1U) != 0U || (len & 1U) != 0U) {
		return -2;
	}
	/*
	 * S29GL 在 CE 为低时按页锁存地址。A16–A18 是 GPIO，必须先抬到新地址、
	 * 再松开 CE 重新选中，否则页首会读成上一个 128KB 块。
	 */
	nor_ce_off();
	for (i = 0U; i < len; i += 2U) {
		uint32_t word_addr = (byte_addr + i) >> 1U;
		uint32_t high = (word_addr >> 16) & 7UL;
		uint16_t word;

		if (high != s_high_addr) {
			nor_ce_off();
			apply_high_addr(word_addr);
			nor_ce_on(ce);
		} else if (i == 0U) {
			nor_ce_on(ce);
		}
		word = nor_read_held(word_addr);
		buf[i] = (uint8_t)(word & 0xFFU);
		buf[i + 1U] = (uint8_t)(word >> 8);
	}
	nor_ce_off();
	return 0;
}

int NorId_EraseBlock(uint8_t ce, uint32_t byte_addr)
{
	if (ce == 0U || (byte_addr & 1U) != 0U) {
		return -2;
	}
	return sector_erase(byte_addr >> 1, ce);
}

int NorId_Program(uint8_t ce, uint32_t byte_addr, const uint8_t *buf, uint32_t len)
{
	uint32_t off;

	if (buf == NULL || ce == 0U || (byte_addr & 1U) != 0U || (len & 1U) != 0U) {
		return -2;
	}
	nor_ce_on(ce);
	nor_write_held(0x0000U, 0x00F0U);
	for (off = 0U; off < len; off += 2U) {
		uint16_t want = (uint16_t)buf[off] |
			(uint16_t)((uint16_t)buf[off + 1U] << 8);
		if (program_word((byte_addr + off) >> 1, want, ce) != 0) {
			nor_write_held(0x0000U, 0x00F0U);
			nor_ce_off();
			return -1;
		}
	}
	nor_write_held(0x0000U, 0x00F0U);
	nor_ce_off();
	return 0;
}

void NorId_Idle(void)
{
	uint8_t ce = s_last.ce_used != 0U ? s_last.ce_used : 2U;
	nor_reset(ce);
	nor_ce_off();
	HAL_GPIO_WritePin(GPIOG, GPIO_PIN_9 | GPIO_PIN_11, GPIO_PIN_SET);
}

static void read_words(uint32_t word_addr, uint16_t *buf, uint32_t nwords, uint8_t ce)
{
	uint32_t i;
	for (i = 0; i < nwords; i++) {
		buf[i] = nor_read(word_addr + i, ce);
	}
}

int NorId_RunVerifyTest(nor_verify_result_t *out)
{
	const nor_id_info_t *id = &s_last;
	nor_verify_result_t *v = &s_verify;
	uint8_t ce;
	uint32_t size;
	uint32_t erase_sz;
	uint32_t sector_count;
	uint32_t n;
	uint32_t t0;
	int rc;
	uint16_t w0, w1, w2, w3;
	uint16_t r0, r1, r2, r3;

	memset(v, 0, sizeof(*v));
	v->magic = NOR_VERIFY_MAGIC;
	v->phase = 0U;

	if (!s_fsmc_ready || id->result != NOR_ID_RESULT_OK) {
		vset_reason(v, "probe not OK");
		v->phase = 3U;
		if (out) { *out = *v; }
		return -1;
	}

	ce = id->ce_used;
	v->manuf = id->manuf;
	v->device = id->device;
	v->ce_used = ce;
	size = id->size_bytes;
	erase_sz = id->erase_bytes;
	if (size < 0x10000UL) {
		size = 16UL * 1024UL * 1024UL;
	}
	if (erase_sz < 0x1000UL) {
		erase_sz = 128UL * 1024UL;
	}
	v->size_bytes = size;
	v->erase_bytes = erase_sz;
	sector_count = size / erase_sz;
	if (sector_count == 0U || sector_count > NOR_SECTOR_MAX) {
		sector_count = NOR_SECTOR_MAX;
	}
	v->sector_count = sector_count;
	for (n = 0; n < NOR_SECTOR_MAX; n++) {
		v->status[n] = 0xFFU; /* pending */
	}

	printf("[nor] FULL VERIFY sectors=%lu size=%lu erase=%lu CE%u\r\n",
		(unsigned long)sector_count, (unsigned long)size,
		(unsigned long)erase_sz, (unsigned)ce);

	t0 = HAL_GetTick();
	v->phase = 1U; /* erase+write */
	v->write_ok = 1U;

	for (n = 0; n < sector_count; n++) {
		uint32_t byte_addr = n * erase_sz;
		uint32_t word_addr = byte_addr / 2UL;
		uint16_t mark = (uint16_t)(n + 1U);

		v->done_sectors = (uint16_t)n;
		v->written[n] = mark;
		v->elapsed_ms = HAL_GetTick() - t0;

		/* Yield so heartbeat / UI keep running during long erase. */
		taskYIELD();

		rc = sector_erase(word_addr, ce);
		if (rc != 0) {
			v->status[n] = 1U;
			v->write_ok = 0U;
			v->fail_sectors++;
			if (v->fail_sectors == 1U) {
				v->fail_index = (uint16_t)n;
				v->fail_addr = byte_addr;
				v->actual_word = nor_read(word_addr, ce);
				vset_reason(v, "sector erase fail");
			}
			printf("[nor] ERASE FAIL sector=%lu addr=0x%08lX\r\n",
				(unsigned long)n, (unsigned long)byte_addr);
			continue;
		}

		/* Mark: MAGIC, N+1, addr_lo, addr_hi */
		w0 = NOR_MARK_MAGIC;
		w1 = mark;
		w2 = (uint16_t)(byte_addr & 0xFFFFU);
		w3 = (uint16_t)((byte_addr >> 16) & 0xFFFFU);

		if (program_word(word_addr + 0U, w0, ce) != 0 ||
		    program_word(word_addr + 1U, w1, ce) != 0 ||
		    program_word(word_addr + 2U, w2, ce) != 0 ||
		    program_word(word_addr + 3U, w3, ce) != 0) {
			v->status[n] = 2U;
			v->write_ok = 0U;
			v->fail_sectors++;
			if (v->fail_sectors == 1U) {
				v->fail_index = (uint16_t)n;
				v->fail_addr = byte_addr;
				v->expect_word = w1;
				v->actual_word = nor_read(word_addr + 1U, ce);
				vset_reason(v, "sector program fail");
			}
			printf("[nor] PROG FAIL sector=%lu addr=0x%08lX\r\n",
				(unsigned long)n, (unsigned long)byte_addr);
			continue;
		}

		v->status[n] = 0U; /* write ok */
		if ((n & 7U) == 0U) {
			printf("[nor] WRITE ok sector=%lu/%lu mark=%u\r\n",
				(unsigned long)n, (unsigned long)sector_count, (unsigned)mark);
		}
	}

	v->done_sectors = (uint16_t)sector_count;
	v->elapsed_ms = HAL_GetTick() - t0;
	printf("[nor] WRITE phase done fail=%u elapsed=%lu ms\r\n",
		(unsigned)v->fail_sectors, (unsigned long)v->elapsed_ms);

	v->phase = 2U; /* readback */
	v->read_ok = 1U;
	v->match_ok = 1U;
	nor_reset(ce);
	HAL_Delay(2);

	for (n = 0; n < sector_count; n++) {
		uint32_t byte_addr = n * erase_sz;
		uint32_t word_addr = byte_addr / 2UL;
		uint16_t mark = (uint16_t)(n + 1U);

		v->done_sectors = (uint16_t)n;
		v->elapsed_ms = HAL_GetTick() - t0;
		taskYIELD();

		if (v->status[n] != 0U) {
			/* already failed in write phase */
			v->readback[n] = nor_read(word_addr + 1U, ce);
			v->match_ok = 0U;
			continue;
		}

		r0 = nor_read(word_addr + 0U, ce);
		r1 = nor_read(word_addr + 1U, ce);
		r2 = nor_read(word_addr + 2U, ce);
		r3 = nor_read(word_addr + 3U, ce);
		v->readback[n] = r1;

		w0 = NOR_MARK_MAGIC;
		w1 = mark;
		w2 = (uint16_t)(byte_addr & 0xFFFFU);
		w3 = (uint16_t)((byte_addr >> 16) & 0xFFFFU);

		if (r0 != w0 || r1 != w1 || r2 != w2 || r3 != w3) {
			v->status[n] = 3U;
			v->match_ok = 0U;
			v->read_ok = 0U;
			v->fail_sectors++;
			if (v->fail_index == 0U && v->fail_addr == 0U &&
			    v->reason[0] == '\0') {
				/* first mismatch detail if write phase was clean */
			}
			if (v->fail_sectors == 1U || v->reason[0] == '\0') {
				v->fail_index = (uint16_t)n;
				v->fail_addr = byte_addr;
				v->expect_word = w1;
				v->actual_word = r1;
				vset_reason(v, "sector read mismatch");
			}
			printf("[nor] READ MISMATCH sector=%lu exp=%u got=%u\r\n",
				(unsigned long)n, (unsigned)w1, (unsigned)r1);
		} else {
			v->ok_sectors++;
		}
	}

	v->done_sectors = (uint16_t)sector_count;
	v->elapsed_ms = HAL_GetTick() - t0;
	v->phase = 3U;

	{
		uint32_t pending = 0;
		for (n = 0; n < sector_count; n++) {
			if (v->status[n] == 0xFFU) {
				pending++;
				v->fail_sectors++;
			}
		}
		if (pending != 0U && v->reason[0] == '\0') {
			vset_reason(v, "incomplete (pending sectors)");
		}
	}

	if (v->fail_sectors == 0U && v->ok_sectors == (uint16_t)sector_count) {
		v->pass = 1U;
		v->write_ok = 1U;
		v->read_ok = 1U;
		v->match_ok = 1U;
		vset_reason(v, "PASS all sector marks write+read");
	} else if (v->reason[0] == '\0') {
		vset_reason(v, "FAIL some sectors");
	}

	printf("[nor] FULL VERIFY pass=%u ok=%u fail=%u elapsed=%lu ms\r\n",
		(unsigned)v->pass, (unsigned)v->ok_sectors, (unsigned)v->fail_sectors,
		(unsigned long)v->elapsed_ms);

	if (out) { *out = *v; }
	return v->pass ? 0 : -5;
}

const nor_verify_result_t *NorId_VerifyLast(void)
{
	return &s_verify;
}

/*
 * Parallel NOR parts that answer device ID 227Eh. Word 2 at 0x0E is the
 * density / family code (Infineon GL-S/GL-N/GL-P, S29JL, and the Macronix,
 * EON, ISSI, Winbond and GigaDevice parts that copy the same codes).
 * Word 3 at 0x0F is 2201h on these parts and is not needed to name them.
 */
typedef struct {
	uint16_t manuf;
	const char *prefix;
} nor_vendor_t;

typedef struct {
	uint16_t ext;
	const char *family;
} nor_ext_id_t;

static const nor_vendor_t k_nor_vendors[] = {
	{ 0x0001u, "S29" },
	{ 0x00C2u, "MX29" },
	{ 0x001Cu, "EN29" },
	{ 0x009Du, "IS29" },
	{ 0x00EFu, "W29" },
	{ 0x00C8u, "GD29" },
};

static const nor_ext_id_t k_nor_ext[] = {
	{ 0x2248u, "GL02G" }, /* 2 Gbit, S70 when the manufacturer is Spansion */
	{ 0x2228u, "GL01G" },
	{ 0x2223u, "GL512" },
	{ 0x2222u, "GL256" },
	{ 0x2221u, "GL128" },
	{ 0x2240u, "GL01G" }, /* permanent sector lock, same densities */
	{ 0x2239u, "GL512" },
	{ 0x2238u, "GL256" },
	{ 0x2237u, "GL128" },
	{ 0x2213u, "GL064" },
	{ 0x2202u, "JL064" },
	{ 0x220Au, "JL032" },
};

const char *NorId_ModelName(const nor_id_info_t *info)
{
	static char built[16];
	const char *prefix = NULL;
	const char *family = NULL;
	uint32_t i;
	uint32_t n;

	if (info == NULL || info->device != 0x227EU) {
		return "NOR";
	}
	/* Dual-die 2 Gbit. The S29 prefix would name it wrong. */
	if (info->manuf == 0x0001U && info->device_ext == 0x2248U) {
		return "S70GL02G";
	}
	for (i = 0U; i < (sizeof(k_nor_vendors) / sizeof(k_nor_vendors[0])); i++) {
		if (k_nor_vendors[i].manuf == info->manuf) {
			prefix = k_nor_vendors[i].prefix;
			break;
		}
	}
	for (i = 0U; i < (sizeof(k_nor_ext) / sizeof(k_nor_ext[0])); i++) {
		if (k_nor_ext[i].ext == info->device_ext) {
			family = k_nor_ext[i].family;
			break;
		}
	}
	if (prefix == NULL || family == NULL) {
		return "NOR";
	}
	n = 0U;
	for (i = 0U; prefix[i] != '\0' && n < 15U; i++) {
		built[n++] = prefix[i];
	}
	for (i = 0U; family[i] != '\0' && n < 15U; i++) {
		built[n++] = family[i];
	}
	built[n] = '\0';
	return built;
}
