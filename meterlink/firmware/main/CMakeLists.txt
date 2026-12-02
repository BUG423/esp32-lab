idf_component_register(
    SRCS "main.c" "meter_ir.c" "ml_profile.c" "ml_bus.c" "ml_store.c"
         "ml_network.c" "ml_mqtt.c" "ml_time.c"
    INCLUDE_DIRS "."
    REQUIRES driver nvs_flash meter_protocol meter_core esp_event esp_netif
             esp_timer esp_hw_support esp_system mqtt json mbedtls esp_driver_gpio
    EMBED_TXTFILES "meter_profile.json" "mqtt_ca.pem"
)
