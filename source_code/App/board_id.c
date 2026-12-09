#include "board_id.h"
#include "main.h"
#include <stdio.h>
#include <string.h>

/* I2C1: PB8=SCL, PB9=SDA, AF4 (FK407M2 JPG). M24C02 E0/E1/E2=GND -> 7-bit 0x50 */
#define M24C02_ADDR7          0x50U
#define BOARD_ID_I2C_TIMEOUT  100U

static I2C_HandleTypeDef hi2c1;
static board_id_info_t s_last;


static uint16_t crc16_ccitt(const uint8_t *data, uint16_t len)
{
	uint16_t crc = 0xFFFFU;
	uint16_t i;
	uint8_t bit;
	for (i = 0; i < len; i++) {
		crc ^= (uint16_t)data[i] << 8;
		for (bit = 0; bit < 8U; bit++) {
			if (crc & 0x8000U) {
				crc = (uint16_t)((crc << 1) ^ 0x1021U);
			} else {
				crc <<= 1;
			}
		}
	}
	return crc;
}

static uint8_t record_is_valid(const uint8_t raw[16], uint16_t *profile_out, uint8_t *ver_out)
{
	uint16_t profile;
	uint16_t crc_stored;
	uint16_t crc_calc;
	if (raw[0] != BOARD_ID_MAGIC0 || raw[1] != BOARD_ID_MAGIC1 ||
	    raw[2] != BOARD_ID_MAGIC2 || raw[3] != BOARD_ID_MAGIC3) {
		return 0U;
	}
	profile = (uint16_t)(((uint16_t)raw[4] << 8) | raw[5]);
	if (profile == 0U || profile == 0xFFFFU) {
		return 0U;
	}
	crc_stored = (uint16_t)(((uint16_t)raw[14] << 8) | raw[15]);
	crc_calc = crc16_ccitt(raw, 14);
	if (crc_stored != crc_calc) {
		return 0U;
	}
	if (profile_out) {
		*profile_out = profile;
	}
	if (ver_out) {
		*ver_out = raw[6];
	}
	return 1U;
}

static void set_reason(board_id_info_t *info, const char *msg)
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

/* Release I2C AF pins so we can bit-bang / read levels */
static void i2c_pins_gpio_od(void)
{
	GPIO_InitTypeDef GPIO_InitStruct = {0};

	__HAL_RCC_GPIOB_CLK_ENABLE();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8 | GPIO_PIN_9, GPIO_PIN_SET);
	GPIO_InitStruct.Pin = GPIO_PIN_8 | GPIO_PIN_9;
	GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_OD;
	GPIO_InitStruct.Pull = GPIO_PULLUP;
	GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
	HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);
}

static void i2c_pins_af(void)
{
	GPIO_InitTypeDef GPIO_InitStruct = {0};

	GPIO_InitStruct.Pin = GPIO_PIN_8 | GPIO_PIN_9;
	GPIO_InitStruct.Mode = GPIO_MODE_AF_OD;
	GPIO_InitStruct.Pull = GPIO_PULLUP;
	GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
	GPIO_InitStruct.Alternate = GPIO_AF4_I2C1;
	HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);
}

static void bb_delay(void)
{
	volatile uint32_t n = 50U;
	while (n--) {
		__NOP();
	}
}

/* Returns 1 if slave ACKed 7-bit addr */
static uint8_t bb_probe_addr(uint8_t addr7)
{
	uint8_t i;
	uint8_t ack;
	uint8_t byte = (uint8_t)(addr7 << 1); /* write */

	/* START: SDA high->low while SCL high */
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_SET);
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_SET);
	bb_delay();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_RESET);
	bb_delay();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_RESET);
	bb_delay();

	for (i = 0; i < 8U; i++) {
		if (byte & 0x80U) {
			HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_SET);
		} else {
			HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_RESET);
		}
		bb_delay();
		HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_SET);
		bb_delay();
		HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_RESET);
		byte <<= 1;
	}

	/* ACK bit: release SDA, pulse SCL */
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_SET);
	bb_delay();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_SET);
	bb_delay();
	ack = (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9) == GPIO_PIN_RESET) ? 1U : 0U;
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_RESET);
	bb_delay();

	/* STOP */
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_RESET);
	bb_delay();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_SET);
	bb_delay();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_SET);
	bb_delay();
	return ack;
}

static void bus_recover(void)
{
	uint8_t i;

	i2c_pins_gpio_od();
	/* 9 clocks to free stuck slave */
	for (i = 0; i < 9U; i++) {
		HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_RESET);
		bb_delay();
		HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_SET);
		bb_delay();
	}
	/* STOP */
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_RESET);
	bb_delay();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_SET);
	bb_delay();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_SET);
	bb_delay();
}

void BoardId_Init(void)
{
	memset(&s_last, 0, sizeof(s_last));
	set_reason(&s_last, "init");

	__HAL_RCC_GPIOB_CLK_ENABLE();
	__HAL_RCC_I2C1_CLK_ENABLE();

	/* Soft-reset peripheral before first configure */
	__HAL_RCC_I2C1_FORCE_RESET();
	__HAL_RCC_I2C1_RELEASE_RESET();

	i2c_pins_af();

	hi2c1.Instance = I2C1;
	hi2c1.Init.ClockSpeed = 100000;
	hi2c1.Init.DutyCycle = I2C_DUTYCYCLE_2;
	hi2c1.Init.OwnAddress1 = 0;
	hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
	hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
	hi2c1.Init.OwnAddress2 = 0;
	hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
	hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
	hi2c1.State = HAL_I2C_STATE_RESET;

	if (HAL_I2C_Init(&hi2c1) != HAL_OK) {
		set_reason(&s_last, "I2C1 HAL_I2C_Init fail");
		s_last.result = BOARD_ID_RESULT_ERROR;
		s_last.hal_status = (int32_t)HAL_ERROR;
		return;
	}

	set_reason(&s_last, "I2C1 ready PB8/PB9");
}


uint8_t BoardId_IsPresent(void)
{
	HAL_StatusTypeDef st;

	st = HAL_I2C_IsDeviceReady(&hi2c1, (uint16_t)(M24C02_ADDR7 << 1), 2, 30);
	if (st == HAL_OK) {
		return 1U;
	}
	/* Brief bit-bang confirm when HAL disagrees / bus soft-fail */
	{
		uint8_t bb_ack;
		__HAL_I2C_DISABLE(&hi2c1);
		i2c_pins_gpio_od();
		bb_ack = bb_probe_addr(M24C02_ADDR7);
		hi2c1.State = HAL_I2C_STATE_RESET;
		i2c_pins_af();
		(void)HAL_I2C_Init(&hi2c1);
		return bb_ack ? 1U : 0U;
	}
}

board_id_result_t BoardId_Probe(board_id_info_t *out)
{
	HAL_StatusTypeDef st;
	board_id_info_t info;
	uint8_t mem_addr = 0;
	uint8_t i;
	uint8_t all_ff = 1U;
	uint8_t scl;
	uint8_t sda;
	uint8_t bb_ack;
	char msg[48];

	memset(&info, 0, sizeof(info));
	info.result = BOARD_ID_RESULT_ABSENT;

	/* Idle level check via AF OD + pullup (read IDR) */
	scl = (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_8) == GPIO_PIN_SET) ? 1U : 0U;
	sda = (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9) == GPIO_PIN_SET) ? 1U : 0U;
	printf("[board_id] idle SCL=%u SDA=%u\r\n", (unsigned)scl, (unsigned)sda);

	if (scl == 0U || sda == 0U) {
		printf("[board_id] bus stuck low - recover\r\n");
		__HAL_I2C_DISABLE(&hi2c1);
		bus_recover();
		hi2c1.State = HAL_I2C_STATE_RESET;
		i2c_pins_af();
		(void)HAL_I2C_Init(&hi2c1);
		scl = (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_8) == GPIO_PIN_SET) ? 1U : 0U;
		sda = (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9) == GPIO_PIN_SET) ? 1U : 0U;
	}

	st = HAL_I2C_IsDeviceReady(&hi2c1, (uint16_t)(M24C02_ADDR7 << 1), 5, BOARD_ID_I2C_TIMEOUT);
	info.hal_status = (int32_t)st;

	if (st != HAL_OK) {
		/* Bit-bang confirm + classify */
		__HAL_I2C_DISABLE(&hi2c1);
		i2c_pins_gpio_od();
		bb_ack = bb_probe_addr(M24C02_ADDR7);
		/* restore HAL I2C */
		hi2c1.State = HAL_I2C_STATE_RESET;
		i2c_pins_af();
		(void)HAL_I2C_Init(&hi2c1);

		if (st == HAL_BUSY) {
			info.result = BOARD_ID_RESULT_ERROR;
			set_reason(&info, "I2C BUSY (SR stuck)");
		} else if (bb_ack) {
			info.result = BOARD_ID_RESULT_ERROR;
			set_reason(&info, "bitbang ACK but HAL fail");
		} else if (scl == 0U || sda == 0U) {
			info.result = BOARD_ID_RESULT_ERROR;
			/* snprintf may be heavy; build short msg */
			msg[0] = 'b'; msg[1] = 'u'; msg[2] = 's'; msg[3] = ' ';
			msg[4] = 'S'; msg[5] = 'C'; msg[6] = 'L'; msg[7] = '=';
			msg[8] = (char)('0' + scl);
			msg[9] = ' ';
			msg[10] = 'S'; msg[11] = 'D'; msg[12] = 'A'; msg[13] = '=';
			msg[14] = (char)('0' + sda);
			msg[15] = '\0';
			set_reason(&info, msg);
		} else {
			/* HAL_ERROR or TIMEOUT with idle-high bus = no slave ACK */
			info.result = BOARD_ID_RESULT_ABSENT;
			set_reason(&info, "no ACK @0x50 (SCL/SDA idle H)");
		}
		goto done;
	}

	/* Device ACKed - read 16 bytes from offset 0 */
	st = HAL_I2C_Mem_Read(&hi2c1, (uint16_t)(M24C02_ADDR7 << 1), mem_addr,
			I2C_MEMADD_SIZE_8BIT, info.raw, 16, BOARD_ID_I2C_TIMEOUT);
	info.hal_status = (int32_t)st;

	if (st != HAL_OK) {
		info.result = BOARD_ID_RESULT_ERROR;
		if (st == HAL_TIMEOUT) {
			set_reason(&info, "ACK ok, Mem_Read TIMEOUT");
		} else if (st == HAL_BUSY) {
			set_reason(&info, "ACK ok, Mem_Read BUSY");
		} else {
			set_reason(&info, "ACK ok, Mem_Read ERROR");
		}
		goto done;
	}

	for (i = 0; i < 16U; i++) {
		if (info.raw[i] != 0xFFU) {
			all_ff = 0U;
			break;
		}
	}
	info.blank = all_ff;
	info.valid = 0U;
	info.board_id = BOARD_PROFILE_UNKNOWN;
	info.desc_version = 0U;

	if (all_ff) {
		set_reason(&info, "EEPROM ACK, empty(0xFF)->UNKNOWN");
	} else if (record_is_valid(info.raw, &info.board_id, &info.desc_version)) {
		info.valid = 1U;
		set_reason(&info, "EEPROM ACK, record VALID");
	} else {
		/* Present but magic/CRC/profile bad - treat as unknown device */
		info.board_id = BOARD_PROFILE_UNKNOWN;
		info.desc_version = 0U;
		set_reason(&info, "EEPROM ACK, invalid record");
	}
	info.result = BOARD_ID_RESULT_OK;

done:
	s_last = info;
	if (out != NULL) {
		*out = info;
	}
	printf("[board_id] result=%d hal=%ld id=0x%04X blank=%u valid=%u reason=%s\r\n",
		(int)info.result, (long)info.hal_status, (unsigned)info.board_id,
		(unsigned)info.blank, (unsigned)info.valid, info.reason);
	printf("[board_id] raw:");
	for (i = 0; i < 16U; i++) {
		printf(" %02X", info.raw[i]);
	}
	printf("\r\n");
	return info.result;
}


int BoardId_WriteDesc(const uint8_t data[16])
{
	HAL_StatusTypeDef st;
	uint8_t off;
	uint8_t chunk;
	uint8_t verify[16];
	uint8_t i;
	uint32_t t0;

	if (data == NULL) {
		return -1;
	}

	/* 24C02 page size is commonly 8 bytes - program in 8-byte pages. */
	for (off = 0; off < 16U; off = (uint8_t)(off + 8U)) {
		chunk = 8U;
		st = HAL_I2C_Mem_Write(&hi2c1, (uint16_t)(M24C02_ADDR7 << 1), off,
				I2C_MEMADD_SIZE_8BIT, (uint8_t *)&data[off], chunk, BOARD_ID_I2C_TIMEOUT);
		if (st != HAL_OK) {
			printf("[board_id] WriteDesc Mem_Write fail off=%u st=%d\r\n",
				(unsigned)off, (int)st);
			return -2;
		}
		/* Wait write cycle: poll ACK (max ~20ms) */
		t0 = HAL_GetTick();
		for (;;) {
			st = HAL_I2C_IsDeviceReady(&hi2c1, (uint16_t)(M24C02_ADDR7 << 1), 1, 5);
			if (st == HAL_OK) {
				break;
			}
			if ((HAL_GetTick() - t0) > 30U) {
				printf("[board_id] WriteDesc poll timeout off=%u\r\n", (unsigned)off);
				return -3;
			}
		}
	}

	st = HAL_I2C_Mem_Read(&hi2c1, (uint16_t)(M24C02_ADDR7 << 1), 0,
			I2C_MEMADD_SIZE_8BIT, verify, 16, BOARD_ID_I2C_TIMEOUT);
	if (st != HAL_OK) {
		printf("[board_id] WriteDesc verify read fail st=%d\r\n", (int)st);
		return -4;
	}
	for (i = 0; i < 16U; i++) {
		if (verify[i] != data[i]) {
			printf("[board_id] WriteDesc mismatch @%u w=%02X r=%02X\r\n",
				(unsigned)i, data[i], verify[i]);
			return -5;
		}
	}
	printf("[board_id] WriteDesc OK:");
	for (i = 0; i < 16U; i++) {
		printf(" %02X", verify[i]);
	}
	printf("\r\n");
	return 0;
}

const board_id_info_t *BoardId_Last(void)
{
	return &s_last;
}
