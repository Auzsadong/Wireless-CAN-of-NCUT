#pragma once

#include <stdbool.h>

#include "esp_err.h"

esp_err_t board_io_init(void);
esp_err_t board_io_set_status_led(bool on);
esp_err_t board_io_set_spi_ready(bool ready);
esp_err_t board_io_set_sd_power(bool on);
esp_err_t board_io_set_sd_led(bool on);
int board_io_get_spi_ready_level(void);
int board_io_get_stm_notify_level(void);
int board_io_get_card_detect_level(void);
const char *board_io_get_card_state_name(int pin_level);
const char *board_io_get_sd_power_mode_name(void);
bool board_io_ready_assert_enabled(void);
