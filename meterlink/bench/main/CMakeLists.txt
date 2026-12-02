idf_component_register(
    SRCS "bench_main.c" "bench_modbus.c" "bench_cell.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_wifi esp_event esp_netif mqtt json
             esp_timer esp_driver_uart esp_driver_gpio esp_system esp_hw_support
)
