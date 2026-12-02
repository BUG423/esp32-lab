idf_component_register(SRCS "ml_port_idf.c" "ml_port_nvs_idf.c" INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_timer esp_system esp_hw_support spi_flash esp_partition esp_psram nvs_flash)
