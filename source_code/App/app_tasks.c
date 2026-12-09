#include "app_tasks.h"
#include "led_status.h"
#include "session.h"
#include "usb_cmd.h"
#include "led.h"
#include "ui_wait_insert.h"
#include "FreeRTOS.h"
#include "task.h"

#define HEARTBEAT_STACK   128
#define LED_STACK         160
#define SESSION_STACK     1024
#define USB_STACK         1280
#define UI_STACK          1024

void AppTasks_Start(void)
{
	LedStatus_Init();
	Session_Init();
	UsbCmd_Init();

	LedStatus_PostEvent(LED_EVT_POWER_ON);

	(void)xTaskCreate(LedStatus_Task, "led", LED_STACK, NULL, 3, NULL);
	(void)xTaskCreate(Session_Task, "session", SESSION_STACK, NULL, 2, NULL);
	(void)xTaskCreate(UsbCmd_Task, "usb", USB_STACK, NULL, 2, NULL);
	/* LCD wait-insert anim: pri 3 so UART-blocking session printf cannot freeze first frame. */
	(void)xTaskCreate(UiWaitInsert_Task, "lcd_ui", UI_STACK, NULL, 3, NULL);
    /* PC13 heartbeat is owned by the SysTick hook. */

	vTaskStartScheduler();
}
