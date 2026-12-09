#ifndef __LED_H
#define __LED_H

#include "main.h"

/* Core-board user LED: PC13, active-low */
#define LED1_PIN                 GPIO_PIN_13
#define LED1_PORT                GPIOC
#define __HAL_RCC_LED1_CLK_ENABLE  __HAL_RCC_GPIOC_CLK_ENABLE()

/*
 * Host STATE bi-color LED is DIFFERENTIAL between PC0 and PC1
 * (PC0 - R1 510R - LED - R2 510R - PC1). Same level = off.
 * PG13/PG14 moved to NOR A17/A18. Color ends follow the old pair:
 * PC0 was the PG13 side, PC1 was the PG14 side.
 */
#define STATE_LED_R_PIN          GPIO_PIN_1
#define STATE_LED_R_PORT         GPIOC
#define STATE_LED_G_PIN          GPIO_PIN_0
#define STATE_LED_G_PORT         GPIOC
#define __HAL_RCC_STATE_LED_CLK_ENABLE  __HAL_RCC_GPIOC_CLK_ENABLE()

#define LED1_ON      do { LED1_PORT->BSRR = ((uint32_t)LED1_PIN << 16); } while (0)
#define LED1_OFF     do { LED1_PORT->BSRR = (uint32_t)LED1_PIN; } while (0)
#define LED1_Toggle  HAL_GPIO_TogglePin(LED1_PORT, LED1_PIN)

#define STATE_LED_R_ON   do { STATE_LED_R_PORT->BSRR = (uint32_t)STATE_LED_R_PIN; } while (0)
#define STATE_LED_R_OFF  do { STATE_LED_R_PORT->BSRR = ((uint32_t)STATE_LED_R_PIN << 16); } while (0)
#define STATE_LED_G_ON   do { STATE_LED_G_PORT->BSRR = (uint32_t)STATE_LED_G_PIN; } while (0)
#define STATE_LED_G_OFF  do { STATE_LED_G_PORT->BSRR = ((uint32_t)STATE_LED_G_PIN << 16); } while (0)

void LED_Init(void);
void LED_HeartbeatToggle(void);
void LED_StateSetRed(uint8_t on);
void LED_StateSetGreen(uint8_t on);
void LED_StateAllOff(void);

#endif /* __LED_H */
