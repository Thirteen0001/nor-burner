#ifndef NOR_ID_H
#define NOR_ID_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	NOR_ID_RESULT_OK = 0,
	NOR_ID_RESULT_FAIL
} nor_id_result_t;

typedef struct {
	nor_id_result_t result;
	uint16_t manuf;
	uint16_t device;
	uint16_t device_ext;
	uint16_t cfi_q;
	uint16_t cfi_r;
	uint16_t cfi_y;
	uint8_t  ce_used;
	uint32_t size_bytes;
	uint32_t erase_bytes;
	char     reason[64];
} nor_id_info_t;

/* Full-chip sector-mark verify (RAM; dump via OpenOCD). */
#define NOR_VERIFY_MAGIC     0x4E565246u /* 'NVRF' */
#define NOR_SECTOR_MAX       128u
#define NOR_MARK_MAGIC       0x534Bu     /* 'SK' */
/* Mark at sector N start (word0..3):
 *   [0]=NOR_MARK_MAGIC
 *   [1]=N+1          (incrementing 1..128)
 *   [2]=byte_addr lo
 *   [3]=byte_addr hi
 */

typedef struct {
	uint32_t magic;
	uint32_t size_bytes;
	uint32_t erase_bytes;
	uint32_t sector_count;   /* expected sectors */
	uint32_t elapsed_ms;
	uint16_t manuf;
	uint16_t device;
	uint8_t  ce_used;
	uint8_t  phase;          /* 0=init 1=write 2=read 3=done */
	uint8_t  write_ok;
	uint8_t  read_ok;
	uint8_t  match_ok;
	uint8_t  pass;
	uint16_t done_sectors;   /* progress during write/read */
	uint16_t ok_sectors;
	uint16_t fail_sectors;
	uint16_t fail_index;     /* first failing sector */
	uint32_t fail_addr;      /* byte addr of fail */
	uint16_t expect_word;
	uint16_t actual_word;
	uint16_t written[NOR_SECTOR_MAX];   /* expected mark word1 (=N+1) */
	uint16_t readback[NOR_SECTOR_MAX];  /* read mark word1 */
	uint8_t  status[NOR_SECTOR_MAX];    /* 0=ok 1=erase 2=prog 3=mismatch */
	char     reason[96];
} nor_verify_result_t;

void NorId_InitPins(void);
/* 放开 FSMC，把数据线脚交还成输入。FX5U 等其它板在探测前调用。 */
void NorId_ReleaseBus(void);
/* 字地址。A0–A15、A19–A22、DQ、OE#、WE#、NE1 走 FSMC。A16–A18 为 PG12–PG14。 */
uint16_t NorBus_ReadWord(uint32_t word_addr);
void NorBus_WriteWord(uint32_t word_addr, uint16_t data);
nor_id_result_t NorId_Probe(nor_id_info_t *out);
/* slot 为 1..5，只识别这一路片选。 */
nor_id_result_t NorId_ProbeSlot(uint8_t slot, nor_id_info_t *out);
const nor_id_info_t *NorId_Last(void);
/* 厂家号 + 器件号 227E + 地址 0x0E 的扩展 ID。对不上返回 "NOR"。 */
const char *NorId_ModelName(const nor_id_info_t *info);
/* Drop a remembered ID. The next check probes the bus again. */
void NorId_Forget(void);
/* Autoselect only. FFFF or a different ID than the last probe is a failure. */
nor_id_result_t NorId_Check(void);

/* 字节地址，长度必须为偶数。读出的每个字按小端放进 buf。返回 0 成功，-1 超时，-2 参数错误。 */
int NorId_Read(uint8_t ce, uint32_t byte_addr, uint8_t *buf, uint32_t len);
int NorId_EraseBlock(uint8_t ce, uint32_t byte_addr);
int NorId_Program(uint8_t ce, uint32_t byte_addr, const uint8_t *buf, uint32_t len);
void NorId_Idle(void);

/* Erase every sector, write incrementing mark at each start, readback all. */
int NorId_RunVerifyTest(nor_verify_result_t *out);
const nor_verify_result_t *NorId_VerifyLast(void);

#ifdef __cplusplus
}
#endif

#endif /* NOR_ID_H */
