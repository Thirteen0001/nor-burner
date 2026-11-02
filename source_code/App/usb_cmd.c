#include "usb_cmd.h"
#include "usart.h"
#include "session.h"
#include "led_status.h"
#include "FreeRTOS.h"
#include "task.h"
#include <stdio.h>

void UsbCmd_Init(void)
{
	/* CDC later; USART1 already inited in main before scheduler. */
}

void UsbCmd_Log(const char *msg)
{
	if (msg == NULL) {
		return;
	}
	printf("[usb] %s\r\n", msg);
}

void UsbCmd_Task(void *arg)
{
	TickType_t last = xTaskGetTickCount();

	(void)arg;
	UsbCmd_Log("usb_cmd task online (USART1 bridge)");

	for (;;) {
		vTaskDelayUntil(&last, pdMS_TO_TICKS(2000));
		printf("[usb] status: session=%d led_mode=%d\r\n",
			(int)Session_GetState(),
			(int)LedStatus_GetMode());
	}
}
