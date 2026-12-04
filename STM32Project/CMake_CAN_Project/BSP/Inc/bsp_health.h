#ifndef BSP_HEALTH_H
#define BSP_HEALTH_H

#include <stdint.h>

#define BSP_HEALTH_MAGIC          0x4743414EU
#define BSP_HEALTH_STRUCT_VERSION 3U
#define BSP_FIRMWARE_VERSION      "0.4.0-CANSPI"

typedef struct
{
    uint32_t magic;
    uint32_t struct_version;
    char firmware_version[16];
    uint32_t reset_flags_raw;
    uint32_t sysclk_hz;
    uint32_t hclk_hz;
    uint32_t pclk1_hz;
    uint32_t pclk2_hz;
    uint64_t uptime_us;
    uint32_t timebase_source; /* 1 = TIM2 1 us hardware counter, 0 = HAL tick fallback */
    uint32_t time_overflow_count;
    uint16_t vin_adc_raw;
    uint16_t vin_adc_valid;
    uint32_t gpio_init_errors;
    uint32_t time_init_errors;
    uint32_t adc_init_errors;
    uint32_t adc_sample_errors;
    uint32_t can_init_errors;
    uint32_t can_loopback_test_errors;
    uint32_t spi_link_init_errors;
    uint32_t spi_protocol_selftest_errors;
    uint32_t watchdog_enabled; /* P1 leaves IWDG/WWDG disabled */
} BSP_HealthStats_t;

/* Exported as a volatile symbol for read-only inspection through SWD/debugger. */
extern volatile BSP_HealthStats_t g_bsp_health;

void BSP_Health_Init(void);
void BSP_Health_UpdateClockInfo(void);
void BSP_Health_UpdateRuntime(uint64_t uptime_us, uint32_t time_overflow_count,
                              uint32_t hardware_timebase_active);
void BSP_Health_UpdateVinRaw(uint16_t raw_value);

#endif /* BSP_HEALTH_H */
