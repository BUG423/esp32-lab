/**
 * bytepet - application entry point
 *
 * 电子宠物复活了 — a Tamagotchi-style virtual pet on ESP32.
 */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_event.h"
#include "nvs_flash.h"

#include "pet.h"
#include "wifi_manager.h"
#include "web_server.h"
#include "button.h"
#include "display.h"

static const char *TAG = "main";

void app_main(void)
{
    ESP_LOGI(TAG, "=== bytepet 电子宠物 ===");

    /* NVS first: pet state lives there */
    esp_err_t err = nvs_flash_init();
    /* Preserve existing NVS on errors; recovery must be explicitly requested. */
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(pet_init());
    ESP_ERROR_CHECK(button_init());
    esp_err_t display_err = display_start();
    if (display_err != ESP_OK) ESP_LOGW(TAG, "OLED unavailable: %s", esp_err_to_name(display_err));

    ESP_ERROR_CHECK(wifi_manager_start());

    char ip[16];
    wifi_manager_get_ip(ip, sizeof(ip));
    ESP_LOGI(TAG, "dashboard: http://%s/", ip);

    ESP_ERROR_CHECK(web_server_start());

    /* app_main returns; everything else runs in FreeRTOS tasks */
}
