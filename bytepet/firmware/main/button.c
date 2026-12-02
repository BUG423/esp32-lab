/**
 * bytepet - physical button driver
 *
 * GPIO button (default 0, active-low):
 *   short press (< 800 ms)  -> feed
 *   long press  (>= 800 ms) -> play
 */
#include "button.h"
#include "lab_button.h"
#include "esp_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"

#include "pet.h"
#include "sdkconfig.h"

static const char *TAG = "button";

#define BUTTON_POLL_MS     20
#define BUTTON_LONG_MS     800
#define BUTTON_DEBOUNCE_MS 40

static void button_task(void *arg)
{
    (void)arg;
    lab_button_t button = {0};
    while (true) {
        uint64_t now = esp_timer_get_time() / 1000;
        int edge = lab_button_update(&button,
            gpio_get_level(CONFIG_BYTEPET_BUTTON_GPIO) == 0, now, BUTTON_DEBOUNCE_MS);
        if (edge == -1) pet_do_action(now - button.pressed_ms >= BUTTON_LONG_MS ?
            PET_ACTION_PLAY : PET_ACTION_FEED);
        vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_MS));
    }
}

esp_err_t button_init(void)
{
    gpio_config_t io_cfg = {
        .pin_bit_mask = 1ULL << CONFIG_BYTEPET_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(err));
        return err;
    }

    BaseType_t ok = xTaskCreate(button_task, "button", 2560, NULL, 6, NULL);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "button ready on GPIO %d", CONFIG_BYTEPET_BUTTON_GPIO);
    return ESP_OK;
}
