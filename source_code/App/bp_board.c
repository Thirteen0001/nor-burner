#include "bp_board.h"

#include "bp_device.h"
#include "board_id.h"
#include "nor_id.h"
#include "usb_cmd.h"
#include "usbd_cdc_if.h"
#include "main.h"

#include <string.h>

static bp_device s_dev;

static void port_tx(void *ctx, const uint8_t *data, uint32_t len)
{
	(void)ctx;
	(void)UsbCdc_Write(data, len);
}

static uint32_t port_millis(void *ctx)
{
	(void)ctx;
	return HAL_GetTick();
}

static void port_safe(void *ctx)
{
	(void)ctx;
	NorId_Idle();
}

static void port_poll(void *ctx)
{
	uint8_t buf[64];
	uint32_t n = 0;
	int ch;
	(void)ctx;
	while (n < sizeof(buf) && (ch = UsbCdc_GetChar()) >= 0) {
		buf[n++] = (uint8_t)ch;
	}
	if (n != 0U) {
		bp_device_feed(&s_dev, buf, n);
	}
}

static void port_text(void *ctx, uint8_t byte)
{
	(void)ctx;
	UsbCmd_OnTextByte(byte);
}

static bp_status map_nor(int rc)
{
	if (rc == 0) {
		return BP_OK;
	}
	if (rc == -2) {
		return BP_BAD_ARG;
	}
	return BP_TIMEOUT;
}

static void copy_name(char *dst, const char *src)
{
	uint32_t i;
	for (i = 0; i < 31U && src[i] != '\0'; i++) {
		dst[i] = src[i];
	}
	dst[i] = '\0';
}

/* TSOP48/56 and IQ-R/Q share the FSMC NOR wiring. FX5U does not. */
static int parallel_nor_board(void)
{
	const board_id_info_t *b = BoardId_Last();

	if (b == 0 || b->valid == 0U || b->blank != 0U) {
		return 0;
	}
	return b->board_id == BOARD_PROFILE_TSOP48_56 || b->board_id == BOARD_PROFILE_IQR_Q;
}

static bp_status require_board(void)
{
	board_id_info_t info;
	uint32_t try;

	/* One I2C miss is not "board removed". The bus shares time with NOR
	 * traffic and a single probe often fails while the board is still there. */
	for (try = 0U; try < 3U; try++) {
		if (BoardId_Probe(&info) == BOARD_ID_RESULT_OK && info.valid != 0U && info.blank == 0U) {
			return BP_OK;
		}
	}
	NorId_Forget();
	return BP_NO_BOARD;
}

/* Use the ID from the last scan. Re-running Autoselect before every read
 * leaves FFFE/F0 on the bus and makes a present board look absent. */
static bp_status require_nor(uint8_t slot, const nor_id_info_t **out)
{
	const nor_id_info_t *n = NorId_Last();

	if (!parallel_nor_board()) {
		return BP_NO_CHIP;
	}
	if (n->result != NOR_ID_RESULT_OK || n->ce_used != slot || n->size_bytes == 0U) {
		if (require_board() != BP_OK) {
			return BP_NO_BOARD;
		}
		if (NorId_ProbeSlot(slot, NULL) != NOR_ID_RESULT_OK) {
			return BP_NO_CHIP;
		}
		n = NorId_Last();
	}
	if (n->ce_used == 0U || slot != n->ce_used) {
		return BP_NO_CHIP;
	}
	*out = n;
	return BP_OK;
}

static bp_status port_eeprom_read(void *ctx, uint16_t offset, uint8_t *buf, uint16_t len)
{
	const board_id_info_t *b;
	(void)ctx;
	if ((uint32_t)offset + len > 16U) {
		return BP_OUT_OF_RANGE;
	}
	if (require_board() != BP_OK) {
		return BP_NO_BOARD;
	}
	b = BoardId_Last();
	memcpy(buf, b->raw + offset, len);
	return BP_OK;
}

static void fill_chip(bp_chip_info *out, const nor_id_info_t *n)
{
	out->state = BP_SLOT_READY;
	out->bus = BP_BUS_PARALLEL_NOR;
	out->addr_bytes = 4;
	out->data_width = 16;
	out->capacity = n->size_bytes;
	out->erase_block = n->erase_bytes != 0U ? n->erase_bytes : (128U * 1024U);
	out->write_align = 2;
	out->page_size = 2;
	out->flags = BP_CHIP_F_ERASE_ALL | BP_CHIP_F_FLASH_SEMANTICS;
	out->id_len = 4;
	out->id[0] = (uint8_t)(n->manuf >> 8);
	out->id[1] = (uint8_t)(n->manuf & 0xFFU);
	out->id[2] = (uint8_t)(n->device >> 8);
	out->id[3] = (uint8_t)(n->device & 0xFFU);
	copy_name(out->name, NorId_ModelName(n));
}

static bp_status port_probe(void *ctx, uint8_t slot, bp_chip_info *out)
{
	nor_id_info_t tmp;
	(void)ctx;
	memset(out, 0, sizeof(*out));
	out->state = BP_SLOT_EMPTY;
	if (require_board() != BP_OK || !parallel_nor_board()) {
		return BP_OK;
	}
	if (NorId_ProbeSlot(slot, &tmp) != NOR_ID_RESULT_OK) {
		return BP_OK;
	}
	fill_chip(out, NorId_Last());
	return BP_OK;
}

static bp_status port_read(void *ctx, uint8_t slot, uint8_t region, uint32_t address,
                           uint8_t *buf, uint32_t len)
{
	const nor_id_info_t *n;
	bp_status st;
	(void)ctx;
	if (region != 0U) {
		return BP_UNSUPPORTED;
	}
	st = require_nor(slot, &n);
	if (st != BP_OK) {
		return st;
	}
	if (address + len > n->size_bytes) {
		return BP_OUT_OF_RANGE;
	}
	return map_nor(NorId_Read(n->ce_used, address, buf, len));
}

static bp_status port_erase(void *ctx, uint8_t slot, uint32_t address)
{
	const nor_id_info_t *n;
	bp_status st;
	(void)ctx;
	st = require_nor(slot, &n);
	if (st != BP_OK) {
		return st;
	}
	return map_nor(NorId_EraseBlock(n->ce_used, address));
}

static bp_status port_program(void *ctx, uint8_t slot, uint32_t address, const uint8_t *buf, uint32_t len)
{
	const nor_id_info_t *n;
	bp_status st;
	(void)ctx;
	st = require_nor(slot, &n);
	if (st != BP_OK) {
		return st;
	}
	return map_nor(NorId_Program(n->ce_used, address, buf, len));
}

static const bp_port s_port = {
	.ctx = 0,
	.tx = port_tx,
	.millis = port_millis,
	.pin_safe = port_safe,
	.poll = port_poll,
	.text_byte = port_text,
	.eeprom_size = 16,
	.eeprom_read = port_eeprom_read,
	.eeprom_write = 0,
	.slot_count = 5,
	.chip_probe = port_probe,
	.chip_read = port_read,
	.chip_erase_block = port_erase,
	.chip_program = port_program,
	.pin_hold = 0,
	.pin_set = 0,
	.pin_stat = 0,
	.fw_major = 1,
	.fw_minor = 1,
	.fw_patch = 0,
	.name = "Burner",
	.build = "TSOP NOR",
};

void BpBoard_Init(void)
{
	bp_device_init(&s_dev, &s_port);
}

void BpBoard_Feed(const uint8_t *data, uint32_t len)
{
	bp_device_feed(&s_dev, data, len);
}

void BpBoard_Tick(void)
{
	bp_device_tick(&s_dev);
}

int BpBoard_IsBusy(void)
{
	return bp_device_is_busy(&s_dev);
}
