#include "led.h"

void LED_Init(void)
{
	GPIO_InitTypeDef GPIO_InitStruct = {0};

	__HAL_RCC_LED1_CLK_ENABLE;
	__HAL_RCC_STATE_LED_CLK_ENABLE;

	/* Heartbeat LED off (PC13 high = off) */
	HAL_GPIO_WritePin(LED1_PORT, LED1_PIN, GPIO_PIN_SET);
	GPIO_InitStruct.Pin = LED1_PIN;
	GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
	GPIO_InitStruct.Pull = GPIO_NOPULL;
	GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
	HAL_GPIO_Init(LED1_PORT, &GPIO_InitStruct);

	/* Differential STATE: both low = off */
	HAL_GPIO_WritePin(STATE_LED_R_PORT, STATE_LED_R_PIN, GPIO_PIN_RESET);
	HAL_GPIO_WritePin(STATE_LED_G_PORT, STATE_LED_G_PIN, GPIO_PIN_RESET);
	GPIO_InitStruct.Pin = STATE_LED_R_PIN | STATE_LED_G_PIN;
	HAL_GPIO_Init(STATE_LED_R_PORT, &GPIO_InitStruct);
}

void LED_HeartbeatToggle(void)
{
	LED1_Toggle;
}

/* Mutual-exclusive differential drive: never leave both high while "on". */
void LED_StateSetRed(uint8_t on)
{
	if (on) {
		STATE_LED_G_OFF;
		STATE_LED_R_ON;
	} else {
		STATE_LED_R_OFF;
	}
}

void LED_StateSetGreen(uint8_t on)
{
	if (on) {
		STATE_LED_R_OFF;
		STATE_LED_G_ON;
	} else {
		STATE_LED_G_OFF;
	}
}

void LED_StateAllOff(void)
{
	STATE_LED_R_OFF;
	STATE_LED_G_OFF;
}
