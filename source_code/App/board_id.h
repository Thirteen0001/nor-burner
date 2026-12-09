#ifndef BOARD_ID_H
#define BOARD_ID_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Board profile codes stored in EEPROM (BE uint16) */
#define BOARD_PROFILE_UNKNOWN   0x0000U
#define BOARD_PROFILE_TSOP48_56 0x0001U
#define BOARD_PROFILE_FX5U_CPU  0x0002U
#define BOARD_PROFILE_IQR_Q     0x0003U

/*
 * EEPROM descriptor @ offset 0 (24C02 / M24C02, 256B):
 *   [0..3]  magic  'B''R''D''1' = 42 52 44 31
 *   [4..5]  board_profile big-endian (BOARD_PROFILE_*)
 *   [6]     desc_version (start at 1)
 *   [7]     flags (bit0=production, reserved)
 *   [8..13] reserved / short ASCII tag (optional)
 *   [14..15] CRC16-CCITT (poly 0x1021, init 0xFFFF) over bytes [0..13]
 *
 * Empty / unknown:
 *   - no ACK @0x50
 *   - first 16 bytes all 0xFF
 *   - magic mismatch
 *   - CRC mismatch
 *   - profile 0x0000 / 0xFFFF
 */

#define BOARD_ID_MAGIC0  0x42U /* 'B' */
#define BOARD_ID_MAGIC1  0x52U /* 'R' */
#define BOARD_ID_MAGIC2  0x44U /* 'D' */
#define BOARD_ID_MAGIC3  0x31U /* '1' */

typedef enum {
	BOARD_ID_RESULT_ABSENT = 0, /* no ACK at 0x50 */
	BOARD_ID_RESULT_OK,         /* ACK + Mem_Read OK (may still be blank/invalid) */
	BOARD_ID_RESULT_ERROR       /* bus error / NACK mid-transfer / timeout */
} board_id_result_t;

typedef struct {
	board_id_result_t result;
	uint16_t board_id;      /* profile from EEPROM if valid */
	uint8_t  desc_version;
	uint8_t  blank;         /* 1 if first 16 bytes are 0xFF */
	uint8_t  valid;         /* 1 if magic+CRC+profile OK (识别成功) */
	uint8_t  raw[16];
	int32_t  hal_status;
	char     reason[48];
} board_id_info_t;

void BoardId_Init(void);
uint8_t BoardId_IsPresent(void);
board_id_result_t BoardId_Probe(board_id_info_t *out);
const board_id_info_t *BoardId_Last(void);
/* Write 16-byte descriptor @0; returns 0 on OK (verify readback). */
int BoardId_WriteDesc(const uint8_t data[16]);

#ifdef __cplusplus
}
#endif

#endif /* BOARD_ID_H */
