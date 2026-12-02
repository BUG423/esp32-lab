idf_component_register(SRCS "main.c" "pal_controller.c" "pal_state.c" "board.c"
    INCLUDE_DIRS "." REQUIRES pal_audio pal_transport pal_network nvs_flash esp_driver_gpio esp_timer lab_support)
