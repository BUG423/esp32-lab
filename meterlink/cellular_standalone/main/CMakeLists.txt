idf_component_register(SRCS "main.c" "batch_core.c" "../../bench/main/bench_modbus.c"
    INCLUDE_DIRS "." "../../bench/main"
    PRIV_REQUIRES esp_driver_uart esp_driver_gpio esp_system esp_timer esp_hw_support)
