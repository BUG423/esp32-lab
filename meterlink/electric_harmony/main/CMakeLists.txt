idf_component_register(SRCS "main.c" "selftest.c" "network.c" "nvs_diagnostic.c" "flash_trace.c" "flash_chip_trace.c" INCLUDE_DIRS "."
    PRIV_REQUIRES ml_port ml_iot_hal meter_protocol json esp_event esp_wifi esp_netif esp_system
    esp_app_format esp_hw_support esp_driver_uart mqtt nvs_flash spi_flash)
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_partition_write")
