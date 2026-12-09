#include "fx5u_id.h"
#include "main.h"
#include <stdio.h>
#include <string.h>

/*
 * R5F564ML LFQFP176 SCI boot (RX64M generic boot, connection id 0xC1).
 *   PG6  MD    low  = boot
 *   PG7  UB    low  = SCI (high would be USB boot)
 *   PG11 RES#
 *   PD8  USART3_TX -> PF2/RXD1 pin 31
 *   PD9  USART3_RX <- PF0/TXD1 pin 35
 * Initial baud 9600 8N1. Packet: SOH, length big-endian, command, sum, ETX.
 */

#define SCI_BAUD          9600U
#define SCI_CONNECT_ID    0xC1U
#define SCI_CODE_ORG      0xFFC00000UL
#define SCI_PAGE          256U

static fx5u_id_info_t s_last;
static uint8_t s_page[SCI_PAGE];

static void set_reason(fx5u_id_info_t *info, const char *msg)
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

static void pin_out(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState init)
{
	GPIO_InitTypeDef s = {0};
	HAL_GPIO_WritePin(port, pin, init);
	s.Pin = pin;
	s.Mode = GPIO_MODE_OUTPUT_PP;
	s.Pull = GPIO_NOPULL;
	s.Speed = GPIO_SPEED_FREQ_LOW;
	HAL_GPIO_Init(port, &s);
}

static void sci_set_baud(uint32_t baud)
{
	uint32_t pclk = HAL_RCC_GetPCLK1Freq();

	USART3->CR1 &= ~USART_CR1_UE;
	USART3->BRR = (pclk + (baud / 2U)) / baud;
	USART3->CR1 |= USART_CR1_UE;
}

static void sci_uart_on(void)
{
	GPIO_InitTypeDef g = {0};
	uint32_t pclk;

	__HAL_RCC_GPIOD_CLK_ENABLE();
	__HAL_RCC_USART3_CLK_ENABLE();
	g.Pin = GPIO_PIN_8 | GPIO_PIN_9;
	g.Mode = GPIO_MODE_AF_PP;
	g.Pull = GPIO_PULLUP;
	g.Speed = GPIO_SPEED_FREQ_HIGH;
	g.Alternate = GPIO_AF7_USART3;
	HAL_GPIO_Init(GPIOD, &g);

	USART3->CR1 = 0U;
	USART3->CR2 = 0U;
	USART3->CR3 = 0U;
	pclk = HAL_RCC_GetPCLK1Freq();
	/* OVER8 = 0: BRR = round(PCLK1 / baud). 42 MHz / 9600 = 4375. */
	USART3->BRR = (pclk + (SCI_BAUD / 2U)) / SCI_BAUD;
	USART3->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

static void sci_uart_off(void)
{
	GPIO_InitTypeDef g = {0};

	USART3->CR1 = 0U;
	g.Pin = GPIO_PIN_8 | GPIO_PIN_9;
	g.Mode = GPIO_MODE_INPUT;
	g.Pull = GPIO_PULLUP;
	HAL_GPIO_Init(GPIOD, &g);
}

static int sci_getc(uint32_t timeout_ms)
{
	uint32_t t0 = HAL_GetTick();

	for (;;) {
		uint32_t sr = USART3->SR;
		if ((sr & USART_SR_RXNE) != 0U) {
			return (int)(USART3->DR & 0xFFU);
		}
		if ((sr & USART_SR_ORE) != 0U) {
			(void)USART3->DR;
		}
		if ((HAL_GetTick() - t0) > timeout_ms) {
			return -1;
		}
	}
}

static void sci_putc(uint8_t byte)
{
	uint32_t t0 = HAL_GetTick();

	while ((USART3->SR & USART_SR_TXE) == 0U) {
		if ((HAL_GetTick() - t0) > 20U) {
			return;
		}
	}
	USART3->DR = byte;
	t0 = HAL_GetTick();
	while ((USART3->SR & USART_SR_TC) == 0U) {
		if ((HAL_GetTick() - t0) > 20U) {
			return;
		}
	}
}

static void sci_write(const uint8_t *data, uint32_t len)
{
	uint32_t i;
	for (i = 0U; i < len; i++) {
		sci_putc(data[i]);
	}
}

static int sci_read(uint8_t *dst, uint32_t len, uint32_t first_ms, uint32_t gap_ms)
{
	uint32_t i;
	for (i = 0U; i < len; i++) {
		int ch = sci_getc((i == 0U) ? first_ms : gap_ms);
		if (ch < 0) {
			return -1;
		}
		dst[i] = (uint8_t)ch;
	}
	return 0;
}

static uint8_t sci_sum(const uint8_t *data, uint32_t len)
{
	uint16_t sum = 0U;
	uint32_t i;
	for (i = 0U; i < len; i++) {
		sum = (uint16_t)(sum + data[i]);
	}
	return (uint8_t)(0x100U - (sum & 0xFFU));
}

static void sci_send(uint8_t soh, uint8_t cmd, const uint8_t *data, uint32_t len)
{
	uint8_t pkt[8 + 32];
	uint32_t n;

	if (len > 32U) {
		return;
	}
	n = 1U + len;
	pkt[0] = soh;
	pkt[1] = (uint8_t)(n >> 8);
	pkt[2] = (uint8_t)n;
	pkt[3] = cmd;
	if (len != 0U) {
		memcpy(&pkt[4], data, len);
	}
	pkt[4U + len] = sci_sum(&pkt[1], 3U + len);
	pkt[5U + len] = 0x03U;
	sci_write(pkt, 6U + len);
}

static int sci_status(uint8_t *pkt, uint8_t *pkt_len, uint8_t *res, uint8_t *err)
{
	uint32_t length;
	uint32_t more;
	uint8_t sum_at;

	{
		uint32_t skip;
		int ch = -1;
		for (skip = 0U; skip < 8U; skip++) {
			ch = sci_getc(400U);
			if (ch < 0 || ch == 0x81) {
				break;
			}
		}
		if (ch != 0x81) {
			return -2;
		}
		pkt[0] = 0x81U;
	}
	if (sci_read(&pkt[1], 3U, 30U, 30U) != 0) {
		return -1;
	}
	length = ((uint32_t)pkt[1] << 8) | pkt[2];
	if ((length != 1U) && (length != 2U)) {
		return -3;
	}
	more = (length - 1U) + 2U;
	if (sci_read(&pkt[4], more, 30U, 30U) != 0) {
		return -1;
	}
	sum_at = (uint8_t)(4U + (length - 1U));
	if (sci_sum(&pkt[1], 3U + (length - 1U)) != pkt[sum_at]) {
		return -4;
	}
	if (pkt[sum_at + 1U] != 0x03U) {
		return -5;
	}
	*pkt_len = (uint8_t)(4U + more);
	*res = pkt[3];
	*err = (length == 2U) ? pkt[4] : 0U;
	return 0;
}

static int sci_data(uint8_t cmd, uint8_t *dst, uint32_t len)
{
	uint8_t hdr[4];
	uint32_t length;
	uint32_t i;
	uint8_t sum;
	int ch;

	if (sci_read(hdr, 4U, 500U, 30U) != 0) {
		return -1;
	}
	if (hdr[0] != 0x81U || hdr[3] != cmd) {
		return -2;
	}
	length = ((uint32_t)hdr[1] << 8) | hdr[2];
	if (length != (len + 1U)) {
		return -3;
	}
	sum = (uint8_t)(hdr[1] + hdr[2] + hdr[3]);
	for (i = 0U; i < len; i++) {
		ch = sci_getc(30U);
		if (ch < 0) {
			return -1;
		}
		dst[i] = (uint8_t)ch;
		sum = (uint8_t)(sum + dst[i]);
	}
	ch = sci_getc(30U);
	if (ch < 0 || (uint8_t)(0x100U - sum) != (uint8_t)ch) {
		return -4;
	}
	ch = sci_getc(30U);
	if (ch != 0x03) {
		return -5;
	}
	return 0;
}

static int sci_sync(void)
{
	uint32_t n;
	int ch;
	int last = -1;

	for (n = 0U; n < 50U; n++) {
		sci_putc(0x00U);
		ch = sci_getc(25U);
		last = ch;
		if (ch == 0x00) {
			printf("[fx5u] sci sync ok try=%u\r\n", (unsigned)n);
			return 0;
		}
	}
	printf("[fx5u] sci sync fail last=%d\r\n", last);
	return -1;
}

static void put32be(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static int sci_clock(uint32_t input_hz, uint32_t want_hz)
{
	uint8_t body[8];
	uint8_t pkt[8];
	uint8_t pkt_len = 0U;
	uint8_t res = 0U;
	uint8_t err = 0U;
	int st;

	put32be(&body[0], input_hz);
	put32be(&body[4], want_hz);
	sci_send(0x01U, 0x32U, body, 8U);
	st = sci_status(pkt, &pkt_len, &res, &err);
	if (st != 0 || res != 0x32U) {
		printf("[fx5u] sci clock st=%d res=%02X err=%02X\r\n", st, res, err);
		return -1;
	}
	sci_write(pkt, pkt_len);
	if (sci_data(0x32U, body, 8U) != 0) {
		return -1;
	}
	printf("[fx5u] sci clock in=%02X%02X%02X%02X dev=%02X%02X%02X%02X\r\n",
		body[0], body[1], body[2], body[3], body[4], body[5], body[6], body[7]);
	return 0;
}

static int sci_baud(uint32_t baud)
{
	uint8_t body[4];
	uint8_t pkt[8];
	uint8_t pkt_len = 0U;
	uint8_t res = 0U;
	uint8_t err = 0U;
	int st;

	put32be(body, baud);
	sci_send(0x01U, 0x34U, body, 4U);
	st = sci_status(pkt, &pkt_len, &res, &err);
	if (st != 0 || res != 0x34U) {
		printf("[fx5u] sci baud st=%d res=%02X err=%02X\r\n", st, res, err);
		return -1;
	}
	HAL_Delay(2U);
	sci_set_baud(baud);
	HAL_Delay(2U);
	sci_send(0x01U, 0x00U, NULL, 0U);
	st = sci_status(pkt, &pkt_len, &res, &err);
	printf("[fx5u] sci baud sync st=%d res=%02X err=%02X\r\n", st, res, err);
	if (st != 0 || res != 0x00U) {
		return -1;
	}
	return 0;
}

static int sci_read_page(uint32_t address)
{
	uint8_t body[8];
	uint8_t pkt[8];
	uint8_t pkt_len = 0U;
	uint8_t res = 0U;
	uint8_t err = 0U;
	uint32_t i;
	int st;

	put32be(&body[0], address);
	put32be(&body[4], address + (SCI_PAGE - 1U));
	sci_send(0x01U, 0x15U, body, 8U);
	st = sci_status(pkt, &pkt_len, &res, &err);
	if (st != 0 || res != 0x15U) {
		printf("[fx5u] sci read st=%d res=%02X err=%02X\r\n", st, res, err);
		return -1;
	}
	sci_send(0x81U, 0x15U, NULL, 0U);
	if (sci_data(0x15U, s_page, SCI_PAGE) != 0) {
		printf("[fx5u] sci read data fail\r\n");
		return -1;
	}
	printf("[fx5u] sci flash %08lX:", (unsigned long)address);
	for (i = 0U; i < 16U; i++) {
		printf(" %02X", s_page[i]);
	}
	printf("\r\n");
	return 0;
}

static int sci_up(fx5u_id_info_t *info, uint8_t *idmode)
{
	uint8_t pkt[8];
	uint8_t dev[24];
	uint8_t pkt_len = 0U;
	uint8_t res = 0U;
	uint8_t err = 0U;
	uint8_t endian = 0x01U;
	int ch;
	int st;
	uint32_t i;
	char typ[9];

	sci_set_baud(SCI_BAUD);
	HAL_GPIO_WritePin(GPIOG, GPIO_PIN_11, GPIO_PIN_SET);
	HAL_Delay(50U);

	if (sci_sync() != 0) {
		set_reason(info, "CTRL OK; SCI no sync on PD8/PD9");
		return -1;
	}
	sci_putc(0x55U);
	ch = sci_getc(300U);
	printf("[fx5u] sci connect byte=%d\r\n", ch);
	if (ch != (int)SCI_CONNECT_ID) {
		set_reason(info, "CTRL OK; SCI connect id mismatch");
		return -1;
	}

	sci_send(0x01U, 0x38U, NULL, 0U);
	st = sci_status(pkt, &pkt_len, &res, &err);
	if (st != 0 || res != 0x38U) {
		printf("[fx5u] sci devtype st=%d res=%02X err=%02X\r\n", st, res, err);
		set_reason(info, "CTRL OK; SCI device-type status fail");
		return -1;
	}
	sci_write(pkt, pkt_len);
	if (sci_data(0x38U, dev, 24U) != 0) {
		set_reason(info, "CTRL OK; SCI device-type data fail");
		return -1;
	}
	for (i = 0U; i < 8U; i++) {
		typ[i] = (dev[i] >= 0x20U && dev[i] < 0x7FU) ? (char)dev[i] : '.';
	}
	typ[8] = '\0';
	printf("[fx5u] sci devtype %s words %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X\r\n",
		typ,
		dev[8], dev[9], dev[10], dev[11],
		dev[12], dev[13], dev[14], dev[15],
		dev[16], dev[17], dev[18], dev[19],
		dev[20], dev[21], dev[22], dev[23]);
	printf("[fx5u] sci devraw");
	for (i = 0U; i < 24U; i++) {
		printf(" %02X", dev[i]);
	}
	printf("\r\n");
	info->silicon_id_ok = 1U;
	set_reason(info, "CTRL OK; SCI device type");

	sci_send(0x01U, 0x36U, &endian, 1U);
	st = sci_status(pkt, &pkt_len, &res, &err);
	if (st != 0 || res != 0x36U) {
		printf("[fx5u] sci endian st=%d res=%02X err=%02X\r\n", st, res, err);
		return -1;
	}

	if (sci_clock(16000000UL, 120000000UL) != 0) {
		return -1;
	}
	if (sci_baud(115200UL) != 0) {
		return -1;
	}

	sci_send(0x01U, 0x2CU, NULL, 0U);
	st = sci_status(pkt, &pkt_len, &res, &err);
	if (st != 0 || res != 0x2CU) {
		printf("[fx5u] sci idmode st=%d res=%02X err=%02X\r\n", st, res, err);
		return -1;
	}
	sci_write(pkt, pkt_len);
	if (sci_data(0x2CU, idmode, 1U) != 0) {
		return -1;
	}
	printf("[fx5u] sci idmode=%02X\r\n", *idmode);
	return 0;
}

static int sci_identify(fx5u_id_info_t *info)
{
	static const uint8_t k_id[4][16] = {
		{ 0x46, 0x58, 0x35, 0x55, 0x2D, 0x33, 0x32, 0x4D,
		  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
		{ 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
		  0x4D, 0x32, 0x33, 0x2D, 0x55, 0x35, 0x58, 0x46 },
		{ 0x46, 0x58, 0x35, 0x55, 0x2D, 0x33, 0x32, 0x4D,
		  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
		{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		  0x4D, 0x32, 0x33, 0x2D, 0x55, 0x35, 0x58, 0x46 },
	};
	static const char *const k_name[4] = {
		"FX5U-32M + FF",
		"FX5U-32M rev + FF",
		"FX5U-32M + 00",
		"FX5U-32M rev + 00",
	};
	uint8_t pkt[8];
	uint8_t pkt_len = 0U;
	uint8_t res = 0U;
	uint8_t err = 0U;
	uint8_t idmode = 0xFFU;
	uint32_t n;
	int st = -1;
	uint8_t authed = 0U;

	sci_uart_on();
	HAL_Delay(2U);
	for (n = 0U; n < 4U; n++) {
		HAL_GPIO_WritePin(GPIOG, GPIO_PIN_11, GPIO_PIN_RESET);
		HAL_Delay(5U);
		if (sci_up(info, &idmode) != 0) {
			sci_uart_off();
			return -1;
		}
		if (idmode != 0x00U) {
			authed = 1U;
			break;
		}
		printf("[fx5u] sci try %s\r\n", k_name[n]);
		sci_send(0x01U, 0x30U, k_id[n], 16U);
		st = sci_status(pkt, &pkt_len, &res, &err);
		printf("[fx5u] sci idauth st=%d res=%02X err=%02X\r\n", st, res, err);
		if (st == 0 && res == 0x30U) {
			authed = 1U;
			set_reason(info, k_name[n]);
			break;
		}
	}

	if (authed == 0U) {
		set_reason(info, "FX5U-32M rejected");
		sci_uart_off();
		return 0;
	}
	if (sci_read_page(SCI_CODE_ORG) == 0) {
		set_reason(info, "CTRL OK; SCI ID and flash head");
	}
	sci_uart_off();
	return 0;
}

void Fx5uId_InitPins(void)
{
	__HAL_RCC_GPIOG_CLK_ENABLE();
	pin_out(GPIOG, GPIO_PIN_11, GPIO_PIN_RESET);
	pin_out(GPIOG, GPIO_PIN_6, GPIO_PIN_RESET);
	pin_out(GPIOG, GPIO_PIN_7, GPIO_PIN_RESET);
}

fx5u_id_result_t Fx5uId_Probe(fx5u_id_info_t *out)
{
	fx5u_id_info_t info;

	memset(&info, 0, sizeof(info));
	info.result = FX5U_ID_RESULT_OK;
	__HAL_RCC_GPIOG_CLK_ENABLE();

	printf("[fx5u] probe begin MD=PG6 UB=PG7 RES=PG11 SCI=PD8/PD9\r\n");

	pin_out(GPIOG, GPIO_PIN_11, GPIO_PIN_RESET);
	pin_out(GPIOG, GPIO_PIN_6, GPIO_PIN_RESET);
	pin_out(GPIOG, GPIO_PIN_7, GPIO_PIN_RESET);
	HAL_Delay(5U);

	info.boot_driven = 0U;
	info.ub_driven = 0U;
	info.reset_driven = 0U;
	info.boot_readback =
		(HAL_GPIO_ReadPin(GPIOG, GPIO_PIN_6) == GPIO_PIN_SET) ? 1U : 0U;
	info.ub_readback =
		(HAL_GPIO_ReadPin(GPIOG, GPIO_PIN_7) == GPIO_PIN_SET) ? 1U : 0U;
	info.reset_readback =
		(HAL_GPIO_ReadPin(GPIOG, GPIO_PIN_11) == GPIO_PIN_SET) ? 1U : 0U;

	if (info.boot_readback != 0U || info.ub_readback != 0U || info.reset_readback != 0U) {
		info.result = FX5U_ID_RESULT_FAIL;
		set_reason(&info, "CTRL readback mismatch (check 0ohm/link)");
	} else {
		(void)sci_identify(&info);
	}

	pin_out(GPIOG, GPIO_PIN_6, GPIO_PIN_RESET);
	pin_out(GPIOG, GPIO_PIN_7, GPIO_PIN_RESET);
	pin_out(GPIOG, GPIO_PIN_11, GPIO_PIN_RESET);
	info.reset_driven = 0U;

	s_last = info;
	if (out != NULL) {
		*out = info;
	}

	printf("[fx5u] result=%d boot=%u/%u ub=%u/%u rst=%u/%u sci=%u\r\n",
		(int)info.result,
		(unsigned)info.boot_driven, (unsigned)info.boot_readback,
		(unsigned)info.ub_driven, (unsigned)info.ub_readback,
		(unsigned)info.reset_driven, (unsigned)info.reset_readback,
		(unsigned)info.silicon_id_ok);
	printf("[fx5u] reason=%s\r\n", info.reason);
	return info.result;
}

const fx5u_id_info_t *Fx5uId_Last(void)
{
	return &s_last;
}
