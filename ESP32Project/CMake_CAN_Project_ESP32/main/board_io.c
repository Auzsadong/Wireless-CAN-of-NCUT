#include "board_io.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"

#define STATUS_LED_GPIO ((gpio_num_t)CONFIG_APP_STATUS_LED_GPIO)
#define STATUS_LED_ACTIVE_LEVEL CONFIG_APP_STATUS_LED_ACTIVE_LEVEL
#define SD_LED_GPIO ((gpio_num_t)CONFIG_APP_SD_LED_GPIO)
#define SD_LED_ACTIVE_LEVEL CONFIG_APP_SD_LED_ACTIVE_LEVEL
#define ESP_READY_GPIO ((gpio_num_t)CONFIG_APP_READY_GPIO)
#define ESP_READY_ACTIVE_LEVEL CONFIG_APP_READY_ACTIVE_LEVEL
#define STM_NOTIFY_GPIO ((gpio_num_t)CONFIG_APP_NOTIFY_GPIO)
#define CARD_DETECT_GPIO ((gpio_num_t)CONFIG_APP_CARD_DETECT_GPIO)
#define SD_POWER_GPIO ((gpio_num_t)CONFIG_APP_SD_POWER_GPIO)

#if CONFIG_APP_READY_ASSERT_ENABLE && CONFIG_APP_P3_ELECTRICAL_VALIDATED
#define READY_ASSERT_ENABLED true
#else
#define READY_ASSERT_ENABLED false
#endif

static const char *TAG = "board_io";

static esp_err_t configure_output(gpio_num_t gpio, int initial_level)
{
    gpio_config_t config = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&config), TAG, "gpio_config output GPIO%d", gpio);
    return gpio_set_level(gpio, initial_level);
}

esp_err_t board_io_init(void)
{
    ESP_RETURN_ON_ERROR(
        configure_output(STATUS_LED_GPIO, !STATUS_LED_ACTIVE_LEVEL),
        TAG,
        "status LED setup failed");
    ESP_RETURN_ON_ERROR(
        configure_output(SD_LED_GPIO, !SD_LED_ACTIVE_LEVEL),
        TAG,
        "SD LED setup failed");

    uint64_t input_mask = (1ULL << STM_NOTIFY_GPIO) | (1ULL << CARD_DETECT_GPIO);
#if READY_ASSERT_ENABLED
    ESP_RETURN_ON_ERROR(
        configure_output(ESP_READY_GPIO, !ESP_READY_ACTIVE_LEVEL),
        TAG,
        "ESP_READY setup failed");
#else
    input_mask |= 1ULL << ESP_READY_GPIO;
#endif
#if !CONFIG_APP_SD_POWER_OUTPUT_ENABLE
    input_mask |= 1ULL << SD_POWER_GPIO;
#endif
    gpio_config_t input_config = {
        .pin_bit_mask = input_mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(
        gpio_config(&input_config),
        TAG,
        "input GPIO setup failed");

#if CONFIG_APP_SD_POWER_OUTPUT_ENABLE
    ESP_RETURN_ON_ERROR(
        configure_output(SD_POWER_GPIO, !CONFIG_APP_SD_POWER_ACTIVE_LEVEL),
        TAG,
        "SD power control setup failed");
    ESP_LOGW(TAG,
             "GPIO%d SD power output enabled with active level %d (schematic: TPS22918 ON)",
             SD_POWER_GPIO,
             CONFIG_APP_SD_POWER_ACTIVE_LEVEL);
#else
    ESP_LOGI(TAG,
             "GPIO%d SD power is high-impedance; external pull-down keeps the switch off",
             SD_POWER_GPIO);
#endif

    ESP_LOGI(TAG,
             "GPIO%d ESP_READY mode=%s active_level=%d assert_enabled=%s (polarity unverified)",
             ESP_READY_GPIO,
             READY_ASSERT_ENABLED ? "output" : "high-impedance input",
             ESP_READY_ACTIVE_LEVEL,
             READY_ASSERT_ENABLED ? "yes-electrical-interlock-open" : "no-interlock-closed");
    ESP_LOGI(TAG,
             "GPIO%d NOTIFY and GPIO%d CARD_DETECT are inputs without internal pulls; "
             "CARD_DETECT has external 10-kohm pull-up (low=card present)",
             STM_NOTIFY_GPIO,
             CARD_DETECT_GPIO);
    ESP_LOGI(TAG,
             "GPIO%d status LED active_level=%d (schematic active-high)",
             STATUS_LED_GPIO,
             STATUS_LED_ACTIVE_LEVEL);
    return ESP_OK;
}

esp_err_t board_io_set_status_led(bool on)
{
    const int level = on ? STATUS_LED_ACTIVE_LEVEL : !STATUS_LED_ACTIVE_LEVEL;
    return gpio_set_level(STATUS_LED_GPIO, level);
}

esp_err_t board_io_set_spi_ready(bool ready)
{
#if !READY_ASSERT_ENABLED
    (void)ready;
    return ESP_OK;
#else
    const bool assert_ready = ready && READY_ASSERT_ENABLED;
    const int level = assert_ready ? ESP_READY_ACTIVE_LEVEL : !ESP_READY_ACTIVE_LEVEL;
    return gpio_set_level(ESP_READY_GPIO, level);
#endif
}

int board_io_get_spi_ready_level(void)
{
    return gpio_get_level(ESP_READY_GPIO);
}

esp_err_t board_io_set_sd_power(bool on)
{
#if CONFIG_APP_SD_POWER_OUTPUT_ENABLE
    const int level = on ? CONFIG_APP_SD_POWER_ACTIVE_LEVEL
                         : !CONFIG_APP_SD_POWER_ACTIVE_LEVEL;
    return gpio_set_level(SD_POWER_GPIO, level);
#else
    (void)on;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t board_io_set_sd_led(bool on)
{
    const int level = on ? SD_LED_ACTIVE_LEVEL : !SD_LED_ACTIVE_LEVEL;
    return gpio_set_level(SD_LED_GPIO, level);
}

int board_io_get_stm_notify_level(void)
{
    return gpio_get_level(STM_NOTIFY_GPIO);
}

int board_io_get_card_detect_level(void)
{
    return gpio_get_level(CARD_DETECT_GPIO);
}

const char *board_io_get_card_state_name(int pin_level)
{
#if CONFIG_APP_CARD_DETECT_ACTIVE_LEVEL == 2
    (void)pin_level;
    return "unknown-polarity";
#elif CONFIG_APP_CARD_DETECT_ACTIVE_LEVEL == 1
    return pin_level ? "present" : "absent";
#else
    return pin_level ? "absent" : "present";
#endif
}

const char *board_io_get_sd_power_mode_name(void)
{
#if CONFIG_APP_SD_POWER_OUTPUT_ENABLE
    return "output-enabled";
#else
    return "high-impedance-external-pulldown-off";
#endif
}

bool board_io_ready_assert_enabled(void)
{
    return READY_ASSERT_ENABLED;
}
