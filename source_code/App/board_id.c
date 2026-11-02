#include "board_id.h"
#include <stddef.h>

void BoardId_Init(void)
{
	/* Future: I2C1 + 24C02 init. Pins reserved: I2C1_SCL / I2C1_SDA. */
}

board_id_result_t BoardId_Probe(board_id_info_t *out)
{
	board_id_info_t info;

	info.result = BOARD_ID_RESULT_ABSENT;
	info.board_id = 0;
	info.desc_version = 0;

#if (BOARD_ID_STUB_MODE == 1)
	info.result = BOARD_ID_RESULT_OK;
	info.board_id = 0x0001U;
	info.desc_version = 1U;
#elif (BOARD_ID_STUB_MODE == 2)
	info.result = BOARD_ID_RESULT_ERROR;
	info.board_id = 0;
	info.desc_version = 0;
#else
	info.result = BOARD_ID_RESULT_ABSENT;
#endif

	if (out != NULL) {
		*out = info;
	}
	return info.result;
}
