idf_component_register(SRCS "main.c" "batch_core.c" "meter_core.c" "spool_core.c" "spool_wire.c"
 INCLUDE_DIRS "."
 PRIV_REQUIRES esp_driver_uart esp_driver_gpio esp_system esp_timer esp_hw_support esp_partition mbedtls)
