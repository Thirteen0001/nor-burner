#ifndef FLASH_BUS_H
#define FLASH_BUS_H

#include <stdint.h>

void FlashBus_InitSafePins(void);
void FlashBus_InitFsmc(void);
void FlashBus_ResetTarget(void);
void FlashBus_DeselectAll(void);
uint8_t FlashBus_SelectSlot(uint8_t slot);
uint16_t FlashBus_ReadWord(uint32_t word_address);
void FlashBus_WriteWord(uint32_t word_address, uint16_t value);

#endif
