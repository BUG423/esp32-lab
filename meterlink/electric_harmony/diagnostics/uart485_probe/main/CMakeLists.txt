set(probe_sources "main.c" "stream_buffer.c" "../../../../bench/main/bench_modbus.c")
if(CONFIG_UART485_ENABLE_CELL_BRIDGE)
    list(APPEND probe_sources "../../../../bench/main/bench_cell.c")
endif()
idf_component_register(SRCS ${probe_sources}
    INCLUDE_DIRS "../../../../bench/main"
    PRIV_REQUIRES esp_driver_uart esp_driver_gpio esp_system esp_timer esp_hw_support)
