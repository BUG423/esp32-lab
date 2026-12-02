idf_component_register(
    SRCS
        "main.c"
        "optical.c"
        "pairing.c"
        "protocol.c"
        "wifi_manager.c"
        "web_server.c"
    INCLUDE_DIRS
        "."
    EMBED_FILES
        "web/index.html"
    REQUIRES
        lab_support lab_http
        esp_wifi
        esp_netif
        esp_event
        esp_timer
        esp_http_server
        esp_adc
        esp_driver_gpio esp_driver_rmt
        nvs_flash
        json
        driver
)
