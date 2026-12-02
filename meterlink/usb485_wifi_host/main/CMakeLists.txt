idf_component_register(
    SRCS "usb485_wifi_host.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES usb esp_driver_uart esp_timer esp_system esp_wifi esp_event esp_netif nvs_flash mqtt json
)
