#ifndef BURNER_CONFIG_H
#define BURNER_CONFIG_H

#include <stdint.h>

#define BURNER_FW_VERSION_MAJOR          1u
#define BURNER_FW_VERSION_MINOR          0u

#define BURNER_FLASH_SLOT_COUNT          5u
#define BURNER_FLASH_CAPACITY_BYTES      (16u * 1024u * 1024u)
#define BURNER_FLASH_SECTOR_BYTES        (128u * 1024u)
#define BURNER_FLASH_SECTOR_COUNT        128u
#define BURNER_FLASH_WRITE_BUFFER_BYTES  512u

#define BURNER_FSMC_BASE                 0x60000000UL

#define BURNER_REVERSED_90PIN_DIAG       0u
#define BURNER_CE1_LOOP_DIAG             0u
#define BURNER_CE1_SLOT_INDEX            0u

#define BURNER_ADC_REFERENCE_MV          3300u
#define BURNER_ADC_FULL_SCALE            4095u
#define BURNER_ADC_DIVIDER_NUMERATOR     2u

#endif
