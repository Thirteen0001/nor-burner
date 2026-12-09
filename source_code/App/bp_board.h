#ifndef BP_BOARD_H
#define BP_BOARD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void BpBoard_Init(void);
void BpBoard_Feed(const uint8_t *data, uint32_t len);
void BpBoard_Tick(void);
int BpBoard_IsBusy(void);

#ifdef __cplusplus
}
#endif

#endif
