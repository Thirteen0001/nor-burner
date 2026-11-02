#include "stm32f4xx_hal.h"
#include "FreeRTOS.h"
#include "task.h"

void vApplicationTickHook(void)
{
	HAL_IncTick();
}
