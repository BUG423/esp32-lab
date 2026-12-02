idf_component_register(
    SRCS "usb485_host_test.cpp" "modem_parse.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES usb esp_driver_uart esp_timer esp_system
    )
