/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "gpio.h"

/* USER CODE BEGIN Includes */
#include "app_can_spi.h"
#include "app_can_test.h"
#include "app_led_activity.h"
#include "bsp_adc.h"
#include "bsp_can.h"
#include "bsp_gpio.h"
#include "bsp_health.h"
#include "bsp_rtc.h"
#include "bsp_spi_link.h"
#include "bsp_time.h"

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */
  BSP_Health_Init();

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  /* USER CODE BEGIN 2 */
  if (BSP_GPIO_Init() != HAL_OK)
  {
    ++g_bsp_health.gpio_init_errors;
  }

  if (BSP_RTC_Init() != HAL_OK)
  {
    ++g_bsp_health.time_init_errors;
  }

  if (BSP_Time_Init() != HAL_OK)
  {
    ++g_bsp_health.time_init_errors;
  }

  if (BSP_ADC_Init() != HAL_OK)
  {
    ++g_bsp_health.adc_init_errors;
  }

  if (BSP_CAN_Init() != HAL_OK)
  {
    ++g_bsp_health.can_init_errors;
  }
#if defined(BSP_CAN_AUTORUN_LOOPBACK_TEST)
  else if (BSP_CAN_RunLoopbackSuite() != HAL_OK)
  {
    ++g_bsp_health.can_loopback_test_errors;
  }
#endif

  if (BSP_SPI_Link_Init() != HAL_OK)
  {
    ++g_bsp_health.spi_link_init_errors;
  }
  if (g_bsp_spi_link_stats.protocol_selftest_status != BSP_SPI_SELFTEST_PASS)
  {
    ++g_bsp_health.spi_protocol_selftest_errors;
  }

  (void)App_CanSpi_Init();
  (void)App_CanTest_Init();
  App_LedActivity_Init();

  BSP_Health_UpdateClockInfo();
  g_bsp_health.watchdog_enabled = 0U;

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  uint64_t last_heartbeat_us = BSP_Time_GetUs();
  uint64_t last_adc_us = last_heartbeat_us;
  while (1)
  {
    uint64_t now_us = BSP_Time_GetUs();
    if ((now_us - last_heartbeat_us) >= 500000ULL)
    {
      BSP_GPIO_ToggleLed(BSP_LED_STATUS);
      last_heartbeat_us = now_us;
    }

    if ((now_us - last_adc_us) >= 100000ULL)
    {
      uint16_t vin_raw;
      if (BSP_ADC_ReadVinRaw(&vin_raw) == HAL_OK)
      {
        BSP_Health_UpdateVinRaw(vin_raw);
      }
      else
      {
        ++g_bsp_health.adc_sample_errors;
      }
      last_adc_us = now_us;
    }

    BSP_Health_UpdateRuntime(now_us, BSP_Time_GetOverflowCount(),
                             BSP_Time_IsHardwareActive());
    App_CanTest_Poll();
    App_CanSpi_Pump();
    App_LedActivity_Poll();
    BSP_SPI_Link_Service();
    /* No fixed 1 ms delay: the SPI service blocks per transaction and READY is
     * polled tightly. CAN reception stays interrupt-driven. */
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 4;
  RCC_OscInitStruct.PLL.PLLN = 168;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
#if defined(BSP_SPI_LINK_ENABLE)
  /* The F405 RNG requires its PLLQ input clock in the supported 48 MHz range. */
  RCC_OscInitStruct.PLL.PLLQ = 7;
#else
  RCC_OscInitStruct.PLL.PLLQ = 4;
#endif
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  /* PCLK2 = 84 MHz. BSP_SPI_LINK_PRESCALER selects SCLK:
   * /4 = 21 MHz, /8 = 10.5 MHz, /16 = 5.25 MHz. */
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
