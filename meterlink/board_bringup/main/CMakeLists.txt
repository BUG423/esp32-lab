idf_component_register(SRCS "main.c" "uart485_test.c" "network_probe.c" "../../bench/main/bench_modbus.c"
    INCLUDE_DIRS "." "../../bench/main" PRIV_REQUIRES
    json esp_system esp_app_format esp_hw_support esp_timer spi_flash nvs_flash
    esp_driver_uart esp_driver_gpio esp_driver_usb_serial_jtag esp_psram esp_wifi esp_event esp_netif mqtt)
