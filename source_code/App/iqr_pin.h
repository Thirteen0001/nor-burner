#ifndef IQR_PIN_H
#define IQR_PIN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* IQ-R/Q expansion Flash/control bus manual pin drive.
 * Called only from Session_Task. Safe idle: all CEs high, RESET# high, OE#/WE# high.
 * FSMC AF restored on SAFE. WP# is hardwired to VIO; PG8 is CE3, not WP. */

#define IQR_PIN_TIMEOUT_MS  5000u
#define IQR_PIN_COUNT       47u

typedef enum {
	IQR_PIN_OK = 0,
	IQR_PIN_ERR_NAME,
	IQR_PIN_ERR_WE_PROTECT,
	IQR_PIN_ERR_WP_HW,
	IQR_PIN_ERR_SLOT,
	IQR_PIN_ERR_ARG
} iqr_pin_rc_t;

void IqrPin_Init(void);
void IqrPin_Kick(void);
uint8_t IqrPin_IsManual(void);
void IqrPin_OnTimeoutCheck(void);

int IqrPin_Lookup(const char *name);

iqr_pin_rc_t IqrPin_SafeRelease(void);
iqr_pin_rc_t IqrPin_HoldCe(uint8_t slot_1_to_5);
iqr_pin_rc_t IqrPin_Set(uint8_t net_id, uint8_t level_high);
iqr_pin_rc_t IqrPin_IdentifySlot(uint8_t slot_1_to_5);

void IqrPin_PrintStatus(void);
void IqrPin_PrintResult(iqr_pin_rc_t rc, const char *op, uint8_t net_id, uint8_t level_high);

const char *IqrPin_NetName(uint8_t id);
const char *IqrPin_McuName(uint8_t id);

#ifdef __cplusplus
}
#endif

#endif /* IQR_PIN_H */
