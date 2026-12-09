#include "iqr_pin.h"
#include "iqr_id.h"
#include "flash_bus.h"
#include "main.h"
#include <stdio.h>
#include <string.h>

#define KIND_CE     1u
#define KIND_RESET  2u
#define KIND_OE     3u
#define KIND_WE     4u
#define KIND_ADDR   5u
#define KIND_DQ     6u
#define F_ALWAYS_GPIO  0x02u

typedef struct {
	const char *net;
	const char *mcu;
	GPIO_TypeDef *port;
	uint16_t pin;
	uint8_t kind;
	uint8_t flags;
} iqr_pin_def_t;

static const iqr_pin_def_t s_pins[IQR_PIN_COUNT] = {
	{ "CE1", "PG6", GPIOG, GPIO_PIN_6, KIND_CE, F_ALWAYS_GPIO },
	{ "CE2", "PG7", GPIOG, GPIO_PIN_7, KIND_CE, F_ALWAYS_GPIO },
	{ "CE3", "PG8", GPIOG, GPIO_PIN_8, KIND_CE, F_ALWAYS_GPIO },
	{ "CE4", "PG9", GPIOG, GPIO_PIN_9, KIND_CE, F_ALWAYS_GPIO },
	{ "CE5", "PG10", GPIOG, GPIO_PIN_10, KIND_CE, F_ALWAYS_GPIO },
	{ "RESET", "PG11", GPIOG, GPIO_PIN_11, KIND_RESET, F_ALWAYS_GPIO },
	{ "OE", "PD4", GPIOD, GPIO_PIN_4, KIND_OE, 0 },
	{ "WE", "PD5", GPIOD, GPIO_PIN_5, KIND_WE, 0 },
	{ "A0", "PF0", GPIOF, GPIO_PIN_0, KIND_ADDR, 0 },
	{ "A1", "PF1", GPIOF, GPIO_PIN_1, KIND_ADDR, 0 },
	{ "A2", "PF2", GPIOF, GPIO_PIN_2, KIND_ADDR, 0 },
	{ "A3", "PF3", GPIOF, GPIO_PIN_3, KIND_ADDR, 0 },
	{ "A4", "PF4", GPIOF, GPIO_PIN_4, KIND_ADDR, 0 },
	{ "A5", "PF5", GPIOF, GPIO_PIN_5, KIND_ADDR, 0 },
	{ "A6", "PF12", GPIOF, GPIO_PIN_12, KIND_ADDR, 0 },
	{ "A7", "PF13", GPIOF, GPIO_PIN_13, KIND_ADDR, 0 },
	{ "A8", "PF14", GPIOF, GPIO_PIN_14, KIND_ADDR, 0 },
	{ "A9", "PF15", GPIOF, GPIO_PIN_15, KIND_ADDR, 0 },
	{ "A10", "PG0", GPIOG, GPIO_PIN_0, KIND_ADDR, 0 },
	{ "A11", "PG1", GPIOG, GPIO_PIN_1, KIND_ADDR, 0 },
	{ "A12", "PG2", GPIOG, GPIO_PIN_2, KIND_ADDR, 0 },
	{ "A13", "PG3", GPIOG, GPIO_PIN_3, KIND_ADDR, 0 },
	{ "A14", "PG4", GPIOG, GPIO_PIN_4, KIND_ADDR, 0 },
	{ "A15", "PG5", GPIOG, GPIO_PIN_5, KIND_ADDR, 0 },
	{ "A16", "PG12", GPIOG, GPIO_PIN_12, KIND_ADDR, F_ALWAYS_GPIO },
	{ "A17", "PG13", GPIOG, GPIO_PIN_13, KIND_ADDR, F_ALWAYS_GPIO },
	{ "A18", "PG14", GPIOG, GPIO_PIN_14, KIND_ADDR, F_ALWAYS_GPIO },
	{ "A19", "PE3", GPIOE, GPIO_PIN_3, KIND_ADDR, 0 },
	{ "A20", "PE4", GPIOE, GPIO_PIN_4, KIND_ADDR, 0 },
	{ "A21", "PE5", GPIOE, GPIO_PIN_5, KIND_ADDR, 0 },
	{ "A22", "PE6", GPIOE, GPIO_PIN_6, KIND_ADDR, 0 },
	{ "DQ0", "PD14", GPIOD, GPIO_PIN_14, KIND_DQ, 0 },
	{ "DQ1", "PD15", GPIOD, GPIO_PIN_15, KIND_DQ, 0 },
	{ "DQ2", "PD0", GPIOD, GPIO_PIN_0, KIND_DQ, 0 },
	{ "DQ3", "PD1", GPIOD, GPIO_PIN_1, KIND_DQ, 0 },
	{ "DQ4", "PE7", GPIOE, GPIO_PIN_7, KIND_DQ, 0 },
	{ "DQ5", "PE8", GPIOE, GPIO_PIN_8, KIND_DQ, 0 },
	{ "DQ6", "PE9", GPIOE, GPIO_PIN_9, KIND_DQ, 0 },
	{ "DQ7", "PE10", GPIOE, GPIO_PIN_10, KIND_DQ, 0 },
	{ "DQ8", "PE11", GPIOE, GPIO_PIN_11, KIND_DQ, 0 },
	{ "DQ9", "PE12", GPIOE, GPIO_PIN_12, KIND_DQ, 0 },
	{ "DQ10", "PE13", GPIOE, GPIO_PIN_13, KIND_DQ, 0 },
	{ "DQ11", "PE14", GPIOE, GPIO_PIN_14, KIND_DQ, 0 },
	{ "DQ12", "PE15", GPIOE, GPIO_PIN_15, KIND_DQ, 0 },
	{ "DQ13", "PD8", GPIOD, GPIO_PIN_8, KIND_DQ, 0 },
	{ "DQ14", "PD9", GPIOD, GPIO_PIN_9, KIND_DQ, 0 },
	{ "DQ15", "PD10", GPIOD, GPIO_PIN_10, KIND_DQ, 0 },
};

static uint8_t s_manual;
static uint32_t s_kick;
static uint8_t s_want[IQR_PIN_COUNT];
static uint8_t s_owned[IQR_PIN_COUNT];


static void clocks(void)
{
	__HAL_RCC_GPIOC_CLK_ENABLE();
	__HAL_RCC_GPIOD_CLK_ENABLE();
	__HAL_RCC_GPIOE_CLK_ENABLE();
	__HAL_RCC_GPIOF_CLK_ENABLE();
	__HAL_RCC_GPIOG_CLK_ENABLE();
}

static uint8_t pin_idr(const iqr_pin_def_t *d)
{
	return (d->port->IDR & d->pin) ? 1u : 0u;
}

static uint8_t pin_odr(const iqr_pin_def_t *d)
{
	return (d->port->ODR & d->pin) ? 1u : 0u;
}

static uint8_t pin_mode(const iqr_pin_def_t *d)
{
	uint32_t shift = 0u;
	uint16_t p = d->pin;
	while (p > 1u) {
		p = (uint16_t)(p >> 1);
		shift++;
	}
	return (uint8_t)((d->port->MODER >> (shift * 2u)) & 3u);
}

static uint8_t id_of_kind(uint8_t kind, uint8_t index)
{
	uint8_t i;
	uint8_t n = 0u;
	for (i = 0u; i < IQR_PIN_COUNT; i++) {
		if (s_pins[i].kind == kind) {
			if (n == index) {
				return i;
			}
			n++;
		}
	}
	return 0xFFu;
}

static void as_output(uint8_t id, uint8_t high)
{
	const iqr_pin_def_t *d;
	GPIO_InitTypeDef gpio = {0};
	GPIO_PinState st;
	if (id >= IQR_PIN_COUNT) {
		return;
	}
	d = &s_pins[id];
	st = high ? GPIO_PIN_SET : GPIO_PIN_RESET;
	HAL_GPIO_WritePin(d->port, d->pin, st);
	gpio.Pin = d->pin;
	gpio.Mode = GPIO_MODE_OUTPUT_PP;
	gpio.Pull = GPIO_NOPULL;
	gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
	HAL_GPIO_Init(d->port, &gpio);
	HAL_GPIO_WritePin(d->port, d->pin, st);
	s_owned[id] = 1u;
	s_want[id] = high ? 1u : 0u;
}

static void as_input(uint8_t id)
{
	const iqr_pin_def_t *d;
	GPIO_InitTypeDef gpio = {0};
	if (id >= IQR_PIN_COUNT) {
		return;
	}
	d = &s_pins[id];
	gpio.Pin = d->pin;
	gpio.Mode = GPIO_MODE_INPUT;
	gpio.Pull = GPIO_NOPULL;
	gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
	HAL_GPIO_Init(d->port, &gpio);
	s_owned[id] = 0u;
}

static uint8_t any_ce_low(void)
{
	uint8_t i;
	for (i = 0u; i < 5u; i++) {
		uint8_t id = id_of_kind(KIND_CE, i);
		if (id < IQR_PIN_COUNT && pin_idr(&s_pins[id]) == 0u) {
			return 1u;
		}
	}
	return 0u;
}

static uint8_t we_is_low(void)
{
	uint8_t id = id_of_kind(KIND_WE, 0u);
	if (id >= IQR_PIN_COUNT) {
		return 0u;
	}
	return (pin_idr(&s_pins[id]) == 0u) ? 1u : 0u;
}

static void force_oe_we_high(void)
{
	as_output(id_of_kind(KIND_OE, 0u), 1u);
	as_output(id_of_kind(KIND_WE, 0u), 1u);
}

static void release_dq_hiz(void)
{
	uint8_t i;
	for (i = 0u; i < IQR_PIN_COUNT; i++) {
		if (s_pins[i].kind == KIND_DQ && s_owned[i] != 0u) {
			as_input(i);
		}
	}
}

static void enter_manual(void)
{
	uint8_t i;
	clocks();
	if (s_manual == 0u) {
		for (i = 0u; i < 5u; i++) {
			as_output(id_of_kind(KIND_CE, i), 1u);
		}
		as_output(id_of_kind(KIND_RESET, 0u), 1u);
		force_oe_we_high();
		s_manual = 1u;
	}
	IqrPin_Kick();
}


void IqrPin_Init(void)
{
	uint8_t i;
	s_manual = 0u;
	s_kick = 0u;
	for (i = 0u; i < IQR_PIN_COUNT; i++) {
		s_want[i] = 0xFFu;
		s_owned[i] = 0u;
	}
}

void IqrPin_Kick(void)
{
	s_kick = HAL_GetTick();
}

uint8_t IqrPin_IsManual(void)
{
	return s_manual;
}

void IqrPin_OnTimeoutCheck(void)
{
	if (s_manual != 0u) {
		if ((HAL_GetTick() - s_kick) >= IQR_PIN_TIMEOUT_MS) {
			(void)IqrPin_SafeRelease();
			printf("[pin] OK SAFE timeout=1\r\n");
		}
	}
}

static void norm_name(char *dst, const char *src, unsigned maxn)
{
	unsigned n = 0u;
	unsigned i = 0u;
	char c;
	while (src[i] != 0 && (n + 1u) < maxn) {
		c = src[i++];
		if (c == '#' || c == '-' || c == '_') {
			continue;
		}
		if (c >= 'a' && c <= 'z') {
			c = (char)(c - 32);
		}
		dst[n++] = c;
	}
	dst[n] = 0;
}

int IqrPin_Lookup(const char *name)
{
	char buf[16];
	uint8_t i;
	if (name == 0 || name[0] == 0) {
		return -1;
	}
	norm_name(buf, name, (unsigned)sizeof(buf));
	if (buf[0] == 0) {
		return -1;
	}
	if (strcmp(buf, "WP") == 0 || strcmp(buf, "WPN") == 0 ||
	    strcmp(buf, "WPACC") == 0 || strcmp(buf, "ACC") == 0) {
		return -2;
	}
	if (strcmp(buf, "RST") == 0 || strcmp(buf, "RESETN") == 0 ||
	    strcmp(buf, "RESE") == 0) {
		strcpy(buf, "RESET");
	}
	if (strcmp(buf, "OEN") == 0 || strcmp(buf, "NOE") == 0) {
		strcpy(buf, "OE");
	}
	if (strcmp(buf, "WEN") == 0 || strcmp(buf, "NWE") == 0) {
		strcpy(buf, "WE");
	}
	if (buf[0] == 'D' && buf[1] >= '0' && buf[1] <= '9' && buf[2] != 'Q') {
		/* D0..D15 -> DQ0..DQ15 */
		char tmp[16];
		tmp[0] = 'D';
		tmp[1] = 'Q';
		strcpy(&tmp[2], &buf[1]);
		strcpy(buf, tmp);
	}
	for (i = 0u; i < IQR_PIN_COUNT; i++) {
		if (strcmp(buf, s_pins[i].net) == 0 || strcmp(buf, s_pins[i].mcu) == 0) {
			return (int)i;
		}
	}
	return -1;
}

iqr_pin_rc_t IqrPin_SafeRelease(void)
{
	uint8_t i;
	clocks();
	force_oe_we_high();
	for (i = 0u; i < 5u; i++) {
		as_output(id_of_kind(KIND_CE, i), 1u);
	}
	as_output(id_of_kind(KIND_RESET, 0u), 1u);
	FlashBus_InitFsmc();
	FlashBus_DeselectAll();
	HAL_GPIO_WritePin(GPIOG, GPIO_PIN_11, GPIO_PIN_SET);
	for (i = 0u; i < IQR_PIN_COUNT; i++) {
		s_want[i] = 0xFFu;
		s_owned[i] = 0u;
	}
	s_manual = 0u;
	IqrPin_Kick();
	return IQR_PIN_OK;
}

iqr_pin_rc_t IqrPin_HoldCe(uint8_t slot)
{
	uint8_t i;
	if (slot < 1u || slot > 5u) {
		return IQR_PIN_ERR_SLOT;
	}
	enter_manual();
	force_oe_we_high();
	for (i = 0u; i < 5u; i++) {
		as_output(id_of_kind(KIND_CE, i), (i == (uint8_t)(slot - 1u)) ? 0u : 1u);
	}
	as_output(id_of_kind(KIND_RESET, 0u), 1u);
	IqrPin_Kick();
	return IQR_PIN_OK;
}

iqr_pin_rc_t IqrPin_Set(uint8_t net_id, uint8_t level_high)
{
	const iqr_pin_def_t *d;
	if (net_id >= IQR_PIN_COUNT) {
		return IQR_PIN_ERR_NAME;
	}
	d = &s_pins[net_id];
	enter_manual();
	if (d->kind == KIND_WE && level_high == 0u && any_ce_low() != 0u) {
		return IQR_PIN_ERR_WE_PROTECT;
	}
	if (d->kind == KIND_CE && level_high == 0u && we_is_low() != 0u) {
		return IQR_PIN_ERR_WE_PROTECT;
	}
	if (d->kind == KIND_DQ) {
		force_oe_we_high();
		as_output(net_id, level_high);
		IqrPin_Kick();
		return IQR_PIN_OK;
	}
	if (d->kind == KIND_OE && level_high == 0u) {
		release_dq_hiz();
		as_output(net_id, 0u);
		IqrPin_Kick();
		return IQR_PIN_OK;
	}
	as_output(net_id, level_high);
	IqrPin_Kick();
	return IQR_PIN_OK;
}

static void reapply_wants(void)
{
	uint8_t i;
	uint8_t want_we_low = 0u;
	uint8_t want_oe_low = 0u;
	uint8_t has_dq = 0u;
	enter_manual();
	for (i = 0u; i < IQR_PIN_COUNT; i++) {
		if (s_want[i] == 0xFFu) {
			continue;
		}
		if (s_pins[i].kind == KIND_WE && s_want[i] == 0u) {
			want_we_low = 1u;
			continue;
		}
		if (s_pins[i].kind == KIND_OE && s_want[i] == 0u) {
			want_oe_low = 1u;
			continue;
		}
		if (s_pins[i].kind == KIND_DQ) {
			has_dq = 1u;
			continue;
		}
		as_output(i, s_want[i]);
	}
	if (has_dq != 0u) {
		force_oe_we_high();
		for (i = 0u; i < IQR_PIN_COUNT; i++) {
			if (s_pins[i].kind == KIND_DQ && s_want[i] != 0xFFu) {
				as_output(i, s_want[i]);
			}
		}
	}
	if (want_oe_low != 0u) {
		release_dq_hiz();
		as_output(id_of_kind(KIND_OE, 0u), 0u);
	}
	if (want_we_low != 0u && any_ce_low() == 0u) {
		as_output(id_of_kind(KIND_WE, 0u), 0u);
	}
}

iqr_pin_rc_t IqrPin_IdentifySlot(uint8_t slot)
{
	iqr_slot_info_t z;
	uint8_t want_bak[IQR_PIN_COUNT];
	uint8_t i;
	if (slot < 1u || slot > 5u) {
		return IQR_PIN_ERR_SLOT;
	}
	for (i = 0u; i < IQR_PIN_COUNT; i++) {
		want_bak[i] = s_want[i];
		if (want_bak[i] == 0xFFu && s_owned[i] != 0u &&
		    (s_pins[i].kind == KIND_CE || s_pins[i].kind == KIND_RESET ||
		     s_pins[i].kind == KIND_OE || s_pins[i].kind == KIND_WE ||
		     s_pins[i].kind == KIND_ADDR || s_pins[i].kind == KIND_DQ)) {
			want_bak[i] = pin_odr(&s_pins[i]);
		}
	}
	memset(&z, 0, sizeof(z));
	IqrId_ProbeSlot(slot, &z);
	for (i = 0u; i < IQR_PIN_COUNT; i++) {
		s_want[i] = want_bak[i];
	}
	reapply_wants();
	IqrPin_Kick();
	printf("[pin] ID slot=%u present=0x%02X src=%s manuf=0x%04X device=0x%04X ext=0x%04X rev=0x%04X cfi=0x%04X,0x%04X,0x%04X name=%s reason=%s\r\n",
		(unsigned)z.ce, (unsigned)z.present, (z.src != 0u) ? "gpio" : "fsmc",
		z.manuf, z.device, z.device_ext, z.device_rev,
		z.cfi_q, z.cfi_r, z.cfi_y, z.name, z.reason);
	printf("[pin] BUS fsmc arr0=0x%04X manuf=0x%04X device=0x%04X cfi16=0x%04X,0x%04X,0x%04X\r\n",
		z.fsmc_arr0, z.fsmc_manuf, z.fsmc_device,
		z.fsmc_cfi[0], z.fsmc_cfi[1], z.fsmc_cfi[2]);
	printf("[pin] BUS gpio arr0_ne1h=0x%04X arr0_ne1l=0x%04X manuf=0x%04X device=0x%04X ext=0x%04X rev=0x%04X cfi16=0x%04X,0x%04X,0x%04X\r\n",
		z.gpio_arr0_ne1h, z.gpio_arr0, z.gpio_manuf, z.gpio_device, z.gpio_ext, z.gpio_rev,
		z.gpio_cfi[0], z.gpio_cfi[1], z.gpio_cfi[2]);
	printf("[pin] BUS mid OE=%c WE=%c NE1=%c RST=%c DQ=0x%04X\r\n",
		z.gpio_mid_oe ? 'H' : 'L', z.gpio_mid_we ? 'H' : 'L',
		z.gpio_mid_ne ? 'H' : 'L', z.gpio_mid_rst ? 'H' : 'L',
		z.gpio_mid_dq);
	return IQR_PIN_OK;
}

void IqrPin_PrintStatus(void)
{
	uint8_t i;
	uint8_t held = 0u;
	uint8_t nlow = 0u;
	const char *modestr;
	uint8_t mode;
	uint8_t odr;
	uint8_t idr;
	uint32_t remain = 0u;
	for (i = 0u; i < 5u; i++) {
		uint8_t id = id_of_kind(KIND_CE, i);
		if (id < IQR_PIN_COUNT && pin_idr(&s_pins[id]) == 0u) {
			nlow++;
			held = (uint8_t)(i + 1u);
		}
	}
	if (nlow != 1u) {
		held = (nlow == 0u) ? 0u : 0xFFu;
	}
	if (s_manual != 0u) {
		uint32_t dt = HAL_GetTick() - s_kick;
		remain = (dt >= IQR_PIN_TIMEOUT_MS) ? 0u : (IQR_PIN_TIMEOUT_MS - dt);
	}
	printf("[pin] STAT manual=%u held_ce=%u timeout_ms=%lu remain_ms=%lu\r\n",
		(unsigned)s_manual, (unsigned)held,
		(unsigned long)IQR_PIN_TIMEOUT_MS, (unsigned long)remain);
	printf("[pin] NOTE WP# hardwired to VIO, not a software pin; PG8 is CE3\r\n");
	{
		uint32_t ne_mode = (GPIOD->MODER >> 14) & 3u;
		const char *ne_s = (ne_mode == 2u) ? "AF" : ((ne_mode == 1u) ? "OUT" : "IN");
		printf("[pin] NET NE1 PD7 mode=%s odr=%c idr=%c BCR=0x%08lX\r\n",
			ne_s,
			(GPIOD->ODR & GPIO_PIN_7) ? 'H' : 'L',
			(GPIOD->IDR & GPIO_PIN_7) ? 'H' : 'L',
			(unsigned long)FSMC_Bank1->BTCR[0]);
	}
	for (i = 0u; i < IQR_PIN_COUNT; i++) {
		mode = pin_mode(&s_pins[i]);
		odr = pin_odr(&s_pins[i]);
		idr = pin_idr(&s_pins[i]);
		if (mode == 2u) {
			modestr = "AF";
		} else if (mode == 1u) {
			modestr = "OUT";
		} else {
			modestr = "IN";
		}
		printf("[pin] NET %s %s mode=%s odr=%c idr=%c\r\n",
			s_pins[i].net, s_pins[i].mcu, modestr,
			odr ? 'H' : 'L', idr ? 'H' : 'L');
	}
	printf("[pin] END\r\n");
}

void IqrPin_PrintResult(iqr_pin_rc_t rc, const char *op, uint8_t net_id, uint8_t level_high)
{
	if (op == 0) {
		op = "";
	}
	if (rc == IQR_PIN_OK) {
		if (net_id < IQR_PIN_COUNT) {
			printf("[pin] OK %s %s=%c %s\r\n",
				op, s_pins[net_id].net, level_high ? 'H' : 'L', s_pins[net_id].mcu);
		} else {
			printf("[pin] OK %s\r\n", op);
		}
		return;
	}
	if (rc == IQR_PIN_ERR_WE_PROTECT) {
		printf("[pin] ERR WE_PROTECT cannot lower WE# while a CE is low, or lower a CE while WE# is low\r\n");
		return;
	}
	if (rc == IQR_PIN_ERR_WP_HW) {
		printf("[pin] ERR WP_HW WP# is hardwired to VIO; PG8 is CE3, not WP\r\n");
		return;
	}
	if (rc == IQR_PIN_ERR_SLOT) {
		printf("[pin] ERR SLOT use slot 1..5\r\n");
		return;
	}
	if (rc == IQR_PIN_ERR_NAME) {
		printf("[pin] ERR NAME unknown net\r\n");
		return;
	}
	printf("[pin] ERR ARG\r\n");
}

const char *IqrPin_NetName(uint8_t id)
{
	return (id < IQR_PIN_COUNT) ? s_pins[id].net : "?";
}

const char *IqrPin_McuName(uint8_t id)
{
	return (id < IQR_PIN_COUNT) ? s_pins[id].mcu : "?";
}

