#include "main.h"
#include "stm32f4xx_it.h"
#include "FreeRTOS.h"
#include "task.h"

extern void xPortSysTickHandler(void);

void NMI_Handler(void)
{
	while (1) {
	}
}

void HardFault_Handler(void)
{
	while (1) {
	}
}

void MemManage_Handler(void)
{
	while (1) {
	}
}

void BusFault_Handler(void)
{
	while (1) {
	}
}

void UsageFault_Handler(void)
{
	while (1) {
	}
}

/* SVC_Handler / PendSV_Handler provided by FreeRTOS port.c */

void DebugMon_Handler(void)
{
}

void SysTick_Handler(void)
{
	/* HAL tick is advanced in vApplicationTickHook after scheduler starts.
	 * Before scheduler: keep HAL timebase alive for any early HAL_Delay. */
	if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
		xPortSysTickHandler();
	} else {
		HAL_IncTick();
	}
}


extern PCD_HandleTypeDef hpcd_USB_OTG_FS;

void OTG_FS_IRQHandler(void)
{
	HAL_PCD_IRQHandler(&hpcd_USB_OTG_FS);
}
