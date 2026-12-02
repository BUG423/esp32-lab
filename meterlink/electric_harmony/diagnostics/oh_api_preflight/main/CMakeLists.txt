set(snapshot "${CMAKE_CURRENT_LIST_DIR}/../../../vendor/sources-20261111/openharmony4-api")
set(hal_source "${CMAKE_CURRENT_LIST_DIR}/../../../components/ml_iot_hal")
idf_component_register(SRCS "main.c" "case_bridge.c"
    "${snapshot}/acts/iot_uart_test.c" "${snapshot}/acts/iot_gpio_test.c"
    "${hal_source}/ml_iot_hal.c"
    INCLUDE_DIRS "." "${snapshot}/iot/include" "${hal_source}/include"
    PRIV_REQUIRES json esp_system esp_hw_support esp_app_format esp_timer spi_flash
    esp_psram esp_driver_uart esp_driver_gpio vfs
    WHOLE_ARCHIVE)
