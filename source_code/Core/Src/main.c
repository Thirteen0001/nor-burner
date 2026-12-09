#include "main.h"
#include "led.h"
#include "usart.h"
#include "lcd_spi_169.h"
#include "flash_bus.h"
#include "app_tasks.h"
#include "usb_device.h"
#include "FreeRTOS.h"
#include "task.h"

void SystemClock_Config(void);

static void LCD_BootInit(void)
{
	SPI_LCD_Init();
	/* Landscape 280x240; Direction_H_Flip (MADCTL 0xA0) = H+180°. */
	LCD_SetDirection(Direction_H_Flip);
	LCD_SetBackColor(LCD_BLACK);
	LCD_SetColor(LCD_WHITE);
	LCD_Clear();
}

int main(void)
{
	HAL_Init();
	SystemClock_Config();
	LED_Init();
	USART1_Init();

	/* Match original R order: hold Flash RESET low and CEs high before LCD init. */
	FlashBus_InitSafePins();

	/* USB OTG FS + CDC VCP (PA11/PA12). Same PHY/clock as R demo. */
	MX_USB_DEVICE_Init();

	LCD_BootInit();

	/* Same as R: InitFsmc + ResetTarget after LCD, before tasks. */
	FlashBus_InitFsmc();
	FlashBus_ResetTarget();

	/* Start FreeRTOS tasks (does not return on success). */
	AppTasks_Start();

	Error_Handler();
	while (1) {
	}
}

void SystemClock_Config(void)
{
	RCC_OscInitTypeDef RCC_OscInitStruct = {0};
	RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

	__HAL_RCC_PWR_CLK_ENABLE();
	__HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

	RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
	RCC_OscInitStruct.HSEState = RCC_HSE_ON;
	RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
	RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
	RCC_OscInitStruct.PLL.PLLM = 8;
	RCC_OscInitStruct.PLL.PLLN = 336;
	RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
	RCC_OscInitStruct.PLL.PLLQ = 7;
	if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK) {
		Error_Handler();
	}

	RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK
				| RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
	RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
	RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
	RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
	RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

	if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK) {
		Error_Handler();
	}
}

void Error_Handler(void)
{
	__disable_irq();
	while (1) {
	}
}

