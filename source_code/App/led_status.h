#ifndef LED_STATUS_H
#define LED_STATUS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	LED_EVT_POWER_ON = 0,
	LED_EVT_ID_OK,
	LED_EVT_ID_FAIL,
	LED_EVT_ID_ABSENT,
	LED_EVT_BUSY,
	LED_EVT_IDLE
} led_status_event_t;

typedef enum {
	LED_MODE_SOLID_RED = 0,
	LED_MODE_BLINK_RED,
	LED_MODE_SOLID_GREEN,
	LED_MODE_BLINK_GREEN
} led_status_mode_t;

void LedStatus_Init(void);
void LedStatus_PostEvent(led_status_event_t evt);
led_status_mode_t LedStatus_GetMode(void);
void LedStatus_Task(void *arg);

#ifdef __cplusplus
}
#endif

#endif /* LED_STATUS_H */
