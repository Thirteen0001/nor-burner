#include "stm32f4xx_hal.h"
#include "FreeRTOS.h"
#include "task.h"
#include "led.h"
void vApplicationTickHook(void)
{
    static uint32_t heartbeat_ms;
    HAL_IncTick();
    if (++heartbeat_ms >= 500u) {
        heartbeat_ms = 0u;
        LED_HeartbeatToggle();
    }
}
