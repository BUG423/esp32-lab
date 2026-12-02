idf_component_register(SRCS "repro.cpp"
    INCLUDE_DIRS "$ENV{IDF_PATH}/components/nvs_flash/src"
                 "$ENV{IDF_PATH}/components/nvs_flash/private_include"
                 "$ENV{IDF_PATH}/components/nvs_flash/host_test/nvs_host_test/main"
    WHOLE_ARCHIVE REQUIRES nvs_flash PRIV_REQUIRES spi_flash)
target_link_libraries(${COMPONENT_LIB} PRIVATE Catch2WithMain)
