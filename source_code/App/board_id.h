#ifndef BOARD_ID_H
#define BOARD_ID_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Stub modes until 24C02 is available (I2C1 SDA/SCL):
 * 0 = absent / not identified  -> solid red
 * 1 = force OK                 -> solid green (demo)
 * 2 = force identify error     -> blink red (demo)
 */
#ifndef BOARD_ID_STUB_MODE
#define BOARD_ID_STUB_MODE  0
#endif

typedef enum {
	BOARD_ID_RESULT_ABSENT = 0,
	BOARD_ID_RESULT_OK,
	BOARD_ID_RESULT_ERROR
} board_id_result_t;

typedef struct {
	board_id_result_t result;
	uint16_t board_id;
	uint8_t  desc_version;
} board_id_info_t;

void BoardId_Init(void);
board_id_result_t BoardId_Probe(board_id_info_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BOARD_ID_H */
