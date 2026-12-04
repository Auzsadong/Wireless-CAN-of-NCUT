#include "bsp_health.h"

#include "stm32f4xx_hal.h"

volatile BSP_HealthStats_t g_bsp_health;

void BSP_Health_Init(void)
{
    const char version[] = BSP_FIRMWARE_VERSION;
    uint32_t i;

    g_bsp_health.magic = BSP_HEALTH_MAGIC;
    g_bsp_health.struct_version = BSP_HEALTH_STRUCT_VERSION;
    for (i = 0U; i < sizeof(g_bsp_health.firmware_version); ++i)
    {
        g_bsp_health.firmware_version[i] = (i < (sizeof(version) - 1U)) ? version[i] : '\0';
    }

    g_bsp_health.reset_flags_raw = RCC->CSR;
    __HAL_RCC_CLEAR_RESET_FLAGS();

    g_bsp_health.sysclk_hz = 0U;
    g_bsp_health.hclk_hz = 0U;
    g_bsp_health.pclk1_hz = 0U;
    g_bsp_health.pclk2_hz = 0U;
    g_bsp_health.uptime_us = 0U;
    g_bsp_health.timebase_source = 0U;
    g_bsp_health.time_overflow_count = 0U;
    g_bsp_health.vin_adc_raw = 0U;
    g_bsp_health.vin_adc_valid = 0U;
    g_bsp_health.gpio_init_errors = 0U;
    g_bsp_health.time_init_errors = 0U;
    g_bsp_health.adc_init_errors = 0U;
    g_bsp_health.adc_sample_errors = 0U;
    g_bsp_health.can_init_errors = 0U;
    g_bsp_health.can_loopback_test_errors = 0U;
    g_bsp_health.spi_link_init_errors = 0U;
    g_bsp_health.spi_protocol_selftest_errors = 0U;
    g_bsp_health.watchdog_enabled = 0U;
}

void BSP_Health_UpdateClockInfo(void)
{
    g_bsp_health.sysclk_hz = HAL_RCC_GetSysClockFreq();
    g_bsp_health.hclk_hz = HAL_RCC_GetHCLKFreq();
    g_bsp_health.pclk1_hz = HAL_RCC_GetPCLK1Freq();
    g_bsp_health.pclk2_hz = HAL_RCC_GetPCLK2Freq();
}

void BSP_Health_UpdateRuntime(uint64_t uptime_us, uint32_t time_overflow_count,
                              uint32_t hardware_timebase_active)
{
    g_bsp_health.uptime_us = uptime_us;
    g_bsp_health.time_overflow_count = time_overflow_count;
    g_bsp_health.timebase_source = (hardware_timebase_active != 0U) ? 1U : 0U;
}

void BSP_Health_UpdateVinRaw(uint16_t raw_value)
{
    g_bsp_health.vin_adc_raw = raw_value;
    g_bsp_health.vin_adc_valid = 1U;
}
