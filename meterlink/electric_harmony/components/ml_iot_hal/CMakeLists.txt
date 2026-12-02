set(IOT_PUBLIC_HEADERS "${CMAKE_CURRENT_LIST_DIR}/../../vendor/sources-20261104/openharmony-reference/iothardware_peripheral/interfaces/inner_api")
idf_component_register(SRCS "ml_iot_hal.c" INCLUDE_DIRS "include" "${IOT_PUBLIC_HEADERS}"
    PRIV_REQUIRES esp_driver_uart esp_driver_gpio freertos)
