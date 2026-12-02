#include "board.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "sdkconfig.h"
esp_err_t board_init(void)
{
    const int pins[] = {CONFIG_OPENPAL_PTT_GPIO, CONFIG_OPENPAL_MIC_BCLK_GPIO,
        CONFIG_OPENPAL_MIC_WS_GPIO, CONFIG_OPENPAL_MIC_DIN_GPIO,
        CONFIG_OPENPAL_SPK_BCLK_GPIO, CONFIG_OPENPAL_SPK_WS_GPIO,
        CONFIG_OPENPAL_SPK_DOUT_GPIO,
#if CONFIG_OPENPAL_LED_ENABLE
        CONFIG_OPENPAL_LED_GPIO,
#endif
    };
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
        bool input = i == 0 || i == 3;
        if (!(input ? GPIO_IS_VALID_GPIO(pins[i]) : GPIO_IS_VALID_OUTPUT_GPIO(pins[i])))
            return ESP_ERR_INVALID_ARG;
        for (size_t j = i + 1; j < sizeof(pins) / sizeof(pins[0]); ++j) {
            if (pins[i] == pins[j]) {
                ESP_LOGE("board", "GPIO%d assigned to multiple signals", pins[i]);
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    gpio_config_t button = {.pin_bit_mask = 1ULL << CONFIG_OPENPAL_PTT_GPIO,
        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    esp_err_t err = gpio_config(&button);
    if (err != ESP_OK) return err;
#if CONFIG_OPENPAL_LED_ENABLE
    gpio_config_t led = {.pin_bit_mask = 1ULL << CONFIG_OPENPAL_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT};
    err = gpio_config(&led);
    board_set_led(false);
#endif
    return err;
}
bool board_ptt_pressed(void) { return gpio_get_level(CONFIG_OPENPAL_PTT_GPIO) == 0; }
void board_set_led(bool on)
{
#if CONFIG_OPENPAL_LED_ENABLE
    gpio_set_level(CONFIG_OPENPAL_LED_GPIO, on);
#else
    (void)on;
#endif
}
