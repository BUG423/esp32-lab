/**
 * Physical buttons -> run macros. Button 0 long-press cycles layers.
 */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "buttons.h"
#include "lab_button.h"
#include "esp_timer.h"
#include "macros.h"

static const char *TAG = "buttons";

#define LONG_PRESS_MS 600

static const int BTN_GPIOS[4] = {
    CONFIG_DECKPAD_BTN0_GPIO,
    CONFIG_DECKPAD_BTN1_GPIO,
    CONFIG_DECKPAD_BTN2_GPIO,
    CONFIG_DECKPAD_BTN3_GPIO,
};

static void btn_task(void *arg)
{
    int n = CONFIG_DECKPAD_NUM_BUTTONS;
    if (n > 4) n = 4;
    lab_button_t buttons[4] = {0};
    bool long_fired[4] = {false};

    while (1) {
        for (int i = 0; i < n; i++) {
            uint64_t now = esp_timer_get_time() / 1000;
            int edge = lab_button_update(&buttons[i], gpio_get_level(BTN_GPIOS[i]) == 0, now, 40);
            bool pressed = buttons[i].pressed;

            if (pressed) {
                /* button 0: long-press switches layer */
                if (i == 0 && now - buttons[i].pressed_ms >= LONG_PRESS_MS && !long_fired[i]) {
                    int L = macros_cycle_layer();
                    ESP_LOGI(TAG, "long-press -> layer %d", L);
                    long_fired[i] = true;
                }
            } else if (edge == -1) {
                /* release */
                if (!long_fired[i]) {
                    ESP_LOGI(TAG, "button %d -> macro %d (L%d)", i, i, macros_get_layer());
                    macros_run(i);
                }
                long_fired[i] = false;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}

esp_err_t buttons_init(void)
{
    int n = CONFIG_DECKPAD_NUM_BUTTONS;
    if (n > 4) n = 4;

    for (int i = 0; i < n; i++) {
        if (!GPIO_IS_VALID_GPIO(BTN_GPIOS[i]) || BTN_GPIOS[i] == CONFIG_DECKPAD_LED_GPIO) return ESP_ERR_INVALID_ARG;
        for (int j = 0; j < i; ++j) if (BTN_GPIOS[j] == BTN_GPIOS[i]) return ESP_ERR_INVALID_ARG;
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << BTN_GPIOS[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
        };
        esp_err_t err = gpio_config(&io);
        if (err != ESP_OK) return err;
    }

    if (xTaskCreate(btn_task, "buttons", 3072, NULL, 6, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "%d buttons ready (btn0 long-press = next layer)", n);
    return ESP_OK;
}