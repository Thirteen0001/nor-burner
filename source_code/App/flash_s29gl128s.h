#ifndef FLASH_S29GL128S_H
#define FLASH_S29GL128S_H

#include <stdint.h>

typedef enum
{
    FLASH_PROBE_EMPTY = 0,
    FLASH_PROBE_READY,
    FLASH_PROBE_UNKNOWN,
    FLASH_PROBE_CFI_ERROR
} flash_probe_state_t;

typedef enum
{
    FLASH_WRITE_OK = 0,
    FLASH_WRITE_ERR_ARGUMENT,
    FLASH_WRITE_ERR_NOT_READY,
    FLASH_WRITE_ERR_PROFILE,
    FLASH_WRITE_ERR_RANGE,
    FLASH_WRITE_ERR_NEEDS_ERASE,
    FLASH_WRITE_ERR_TIMEOUT,
    FLASH_WRITE_ERR_PROGRAM,
    FLASH_WRITE_ERR_VERIFY,
    FLASH_WRITE_ERR_ERASE
} flash_write_status_t;

typedef enum
{
    FLASH_SPECIAL_NONE = 0,
    FLASH_SPECIAL_MX29GL_SECURITY = 1,
    FLASH_SPECIAL_S29GL_SSR = 2,
    FLASH_SPECIAL_S29GL_LOCK = 3,
    FLASH_SPECIAL_S29GL_PPB = 4,
    FLASH_SPECIAL_S29GL_PPB_LOCK = 5,
    FLASH_SPECIAL_S29GL_PASSWORD = 6,
    FLASH_SPECIAL_S29GL_DYB = 7
} flash_special_region_t;

#define FLASH_MX29GL_SECURITY_BYTES 256u
#define FLASH_S29GL_SSR_BYTES       1024u
#define FLASH_S29GL_LOCK_BYTES      2u
#define FLASH_S29GL_PPB_BYTES       256u
#define FLASH_S29GL_PPB_LOCK_BYTES  2u
#define FLASH_S29GL_PASSWORD_BYTES  8u
#define FLASH_S29GL_DYB_BYTES       256u

typedef struct
{
    uint32_t start_byte;
    uint32_t block_size_bytes;
    uint32_t block_count;
} flash_erase_region_t;

typedef struct
{
    flash_probe_state_t state;
    uint16_t manufacturer_id;
    uint16_t device_id_1;
    uint16_t device_id_2;
    uint16_t device_id_3;
    uint8_t cfi_q;
    uint8_t cfi_r;
    uint8_t cfi_y;
    uint8_t cfi_size_exp;
    uint8_t cfi_buffer_exp;
    uint8_t command_profile;
    uint32_t capacity_bytes;
    uint32_t sector_size_bytes;
    uint16_t write_buffer_bytes;
    uint8_t erase_region_count;
    flash_erase_region_t erase_regions[4];
    uint16_t cfi_q_raw;
    uint16_t cfi_r_raw;
    uint16_t cfi_y_raw;
    char model_name[32];
} flash_probe_info_t;

typedef void (*flash_operation_service_t)(void);

void S29GL128S_Reset(void);
void S29GL128S_SetOperationService(flash_operation_service_t service);
void S29GL128S_ServiceOperation(void);
void S29GL128S_Probe(flash_probe_info_t *info);
flash_special_region_t S29GL128S_GetSpecialRegion(const flash_probe_info_t *info);
uint32_t S29GL128S_GetSpecialRegionBytes(const flash_probe_info_t *info,
                                         flash_special_region_t region);
uint8_t S29GL128S_IsSpecialRegionSupported(const flash_probe_info_t *info,
                                            flash_special_region_t region);
flash_write_status_t S29GL128S_ReadSpecialRegion(const flash_probe_info_t *info,
                                                  uint8_t *buffer,
                                                  uint32_t buffer_bytes,
                                                  uint32_t *bytes_read);
flash_write_status_t S29GL128S_ReadSpecialRegionByType(const flash_probe_info_t *info,
                                                       flash_special_region_t region,
                                                       uint8_t *buffer,
                                                       uint32_t buffer_bytes,
                                                       uint32_t *bytes_read);
flash_write_status_t S29GL128S_CheckProgramRange(const flash_probe_info_t *info,
                                                 uint32_t word_address,
                                                 const uint16_t *data,
                                                 uint32_t word_count);
flash_write_status_t S29GL128S_ProgramWord(const flash_probe_info_t *info,
                                           uint32_t word_address,
                                           uint16_t value);
flash_write_status_t S29GL128S_ProgramWords(const flash_probe_info_t *info,
                                            uint32_t word_address,
                                            const uint16_t *data,
                                            uint32_t word_count);
flash_write_status_t S29GL128S_EraseSector(const flash_probe_info_t *info,
                                           uint32_t sector_byte_address);
flash_write_status_t S29GL128S_EraseChip(const flash_probe_info_t *info);
uint8_t S29GL128S_IsFullSectorRange(const flash_probe_info_t *info,
                                    uint32_t start_address,
                                    uint32_t length_bytes);

#endif
