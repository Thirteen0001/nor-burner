#include "led_status.h"
#include "led.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

#define LED_BLINK_PERIOD_MS  250U

static QueueHandle_t s_evt_q;
static volatile led_status_mode_t s_mode = LED_MODE_SOLID_RED;

static void apply_mode_outputs(led_status_mode_t mode, uint8_t phase_on)
{
	switch (mode) {
	case LED_MODE_SOLID_RED:
		LED_StateSetGreen(0);
		LED_StateSetRed(1);
		break;
	case LED_MODE_BLINK_RED:
		LED_StateSetGreen(0);
		LED_StateSetRed(phase_on ? 1U : 0U);
		break;
	case LED_MODE_SOLID_GREEN:
		LED_StateSetRed(0);
		LED_StateSetGreen(1);
		break;
	case LED_MODE_BLINK_GREEN:
		LED_StateSetRed(0);
		LED_StateSetGreen(phase_on ? 1U : 0U);
		break;
	default:
		LED_StateAllOff();
		break;
	}
}

static void map_event(led_status_event_t evt)
{
	switch (evt) {
	case LED_EVT_POWER_ON:
	case LED_EVT_ID_ABSENT:
		s_mode = LED_MODE_SOLID_RED;
		break;
	case LED_EVT_ID_FAIL:
		s_mode = LED_MODE_BLINK_RED;
		break;
	case LED_EVT_ID_OK:
	case LED_EVT_IDLE:
		s_mode = LED_MODE_SOLID_GREEN;
		break;
	case LED_EVT_BUSY:
		s_mode = LED_MODE_BLINK_GREEN;
		break;
	default:
		break;
	}
}

void LedStatus_Init(void)
{
	s_evt_q = xQueueCreate(8, sizeof(led_status_event_t));
	s_mode = LED_MODE_SOLID_RED;
	apply_mode_outputs(s_mode, 1);
}

void LedStatus_PostEvent(led_status_event_t evt)
{
	if (s_evt_q != NULL) {
		(void)xQueueSend(s_evt_q, &evt, 0);
	} else {
		map_event(evt);
		apply_mode_outputs(s_mode, 1);
	}
}

led_status_mode_t LedStatus_GetMode(void)
{
	return s_mode;
}

void LedStatus_Task(void *arg)
{
	TickType_t last = xTaskGetTickCount();
	uint8_t phase = 1;
	led_status_event_t evt;

	(void)arg;
	apply_mode_outputs(s_mode, phase);

	for (;;) {
		if (xQueueReceive(s_evt_q, &evt, pdMS_TO_TICKS(LED_BLINK_PERIOD_MS)) == pdTRUE) {
			map_event(evt);
			phase = 1;
			apply_mode_outputs(s_mode, phase);
		} else {
			if (s_mode == LED_MODE_BLINK_RED || s_mode == LED_MODE_BLINK_GREEN) {
				phase = (uint8_t)!phase;
				apply_mode_outputs(s_mode, phase);
			} else {
				apply_mode_outputs(s_mode, 1);
			}
			(void)last;
		}
	}
}
