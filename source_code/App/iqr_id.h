#ifndef IQR_ID_H
#define IQR_ID_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * IQ-R / Q series expansion board (schematic 烧录扩展板_Q-R.pdf).
 * 16-bit NOR identify only (Autoselect + CFI). No erase/program.
 *
 * A16=PG12, A17=PG13, A18=PG14 (GPIO, not FSMC AF).
 * State LED moved to PC0/PC1.
 *   CE1..CE5 = PG6..PG10 (GPIO, idle high)
 *   RESET# = PG11
 *   OE#=PD4, WE#=PD5, FSMC NE1=PD7
 *   WP#/ACC tied to VIO=3V3 in hardware (PG8 is CE3, not WP)
 */

#define IQR_SLOT_COUNT  5U

typedef enum {
	IQR_ID_RESULT_OK = 0,
	IQR_ID_RESULT_FAIL
} iqr_id_result_t;

typedef struct {
	uint8_t  present;
	uint8_t  ce;
	uint16_t manuf;
	uint16_t device;
	uint16_t device_ext;
	uint16_t device_rev;
	uint16_t cfi_q;
	uint16_t cfi_r;
	uint16_t cfi_y;
	uint32_t size_bytes;
	uint32_t erase_bytes;
	uint16_t write_buffer_bytes;
	char     name[32];
	char     reason[48];
	uint16_t fsmc_arr0;
	uint16_t fsmc_manuf;
	uint16_t fsmc_device;
	uint16_t fsmc_cfi[3];
	uint16_t gpio_arr0_ne1h;
	uint16_t gpio_arr0;
	uint16_t gpio_manuf;
	uint16_t gpio_device;
	uint16_t gpio_ext;
	uint16_t gpio_rev;
	uint16_t gpio_cfi[3];
	uint16_t gpio_mid_dq;
	uint8_t  gpio_mid_oe;
	uint8_t  gpio_mid_we;
	uint8_t  gpio_mid_ne;
	uint8_t  gpio_mid_rst;
	uint8_t  src;
} iqr_slot_info_t;

typedef struct {
	iqr_id_result_t result;
	uint8_t  present_count;
	uint8_t  first_ce;
	iqr_slot_info_t slot[5];
	char     reason[80];
} iqr_id_info_t;

void IqrId_InitPins(void);
iqr_id_result_t IqrId_Probe(iqr_id_info_t *out);
void IqrId_ProbeSlot(uint8_t slot_1_to_5, iqr_slot_info_t *out);
const iqr_id_info_t *IqrId_Last(void);

#ifdef __cplusplus
}
#endif

#endif /* IQR_ID_H */
