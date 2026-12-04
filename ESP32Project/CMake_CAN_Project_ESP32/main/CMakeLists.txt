set(app_sources
    "main.c"
    "board_io.c"
    "health_monitor.c"
    "record_sink.c"
    "sd_logger.c"
    "auth.c"
    "can_tx.c"
    "can_config.c"
    "can_web.c"
    "sd_web.c"
    "sd_led.c"
    "time_sync.c"
    "spi_proto_v1.c"
    "spi_session_v1.c"
    "spi_link.c"
    "wifi_ap.c"
    "web_server.c"
    "web_stream.c"
)

if(PSEUDO_DATA_TEST)
    list(APPEND app_sources "pseudo_data.c")
    add_compile_definitions(PSEUDO_DATA_TEST=1)
endif()

if(CONFIG_APP_PROTOCOL_SELFTEST)
    list(APPEND app_sources "spi_proto_v1_selftest.c")
endif()

idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html"
    PRIV_REQUIRES
        esp_driver_gpio
        esp_driver_sdmmc
        esp_driver_spi
        esp_app_format
        esp_event
        esp_http_server
        esp_netif
        esp_psram
        esp_system
        esp_timer
        esp_wifi
        fatfs
        heap
        log
        mbedtls
        nvs_flash
        sdmmc
        spi_flash
)
