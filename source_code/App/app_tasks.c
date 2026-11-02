#include "app_tasks.h"
#include "led_status.h"
#include "session.h"
#include "usb_cmd.h"
#include "led.h"
#include "FreeRTOS.h"
#include "task.h"

#define HEARTBEAT_STACK   128
#define LED_STACK         160
#define SESSION_STACK     256
#define USB_STACK         256

static void Heartbeat_Task(void *arg)
{
	(void)arg;
	for (;;) {
		LED_HeartbeatToggle();
		vTaskDelay(pdMS_TO_TICKS(500));
	}
}

void AppTasks_Start(void)
{
	LedStatus_Init();
	Session_Init();
	UsbCmd_Init();

	LedStatus_PostEvent(LED_EVT_POWER_ON);

	(void)xTaskCreate(LedStatus_Task, "led", LED_STACK, NULL, 3, NULL);
	(void)xTaskCreate(Session_Task, "session", SESSION_STACK, NULL, 2, NULL);
	(void)xTaskCreate(UsbCmd_Task, "usb", USB_STACK, NULL, 2, NULL);
	(void)xTaskCreate(Heartbeat_Task, "hb", HEARTBEAT_STACK, NULL, 1, NULL);

	vTaskStartScheduler();
}
