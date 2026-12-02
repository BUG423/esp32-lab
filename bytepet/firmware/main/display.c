#include "display.h"
#include "sdkconfig.h"
#if CONFIG_BYTEPET_OLED_ENABLE
#include <string.h>
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "pet.h"
static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t device;
static uint8_t frame[1025] = {0x40};
static void pixel(int x, int y) { if (x >= 0 && x < 128 && y >= 0 && y < 64) frame[1 + x + (y / 8) * 128] |= 1 << (y % 8); }
static void rect(int x, int y, int width, int height)
{
    for (int i = x; i < x + width; ++i) for (int j = y; j < y + height; ++j) pixel(i, j);
}
static void label(int y, const uint8_t rows[5])
{
    for (int r = 0; r < 5; ++r) for (int c = 0; c < 3; ++c) if (rows[r] & (4 >> c)) pixel(65 + c, y + r);
}
static void render(const pet_state_t *pet)
{
    memset(frame + 1, 0, sizeof(frame) - 1);
    /* Face and four bars: Hunger, Pleasure, Energy, Cleanliness. */
    for (int x = 8; x < 56; ++x) { pixel(x, 6); pixel(x, 56); }
    for (int y = 7; y < 56; ++y) { pixel(7, y); pixel(56, y); }
    if (pet->sleeping) { rect(17, 24, 8, 2); rect(39, 24, 8, 2); }
    else { rect(18, 20, 5, 8); rect(40, 20, 5, 8); }
    rect(24, pet->happiness > 40 ? 42 : 38, 16, 2);
    if (pet->happiness > 40) { rect(21, 39, 3, 3); rect(40, 39, 3, 3); }
    if (!pet->alive) { rect(17, 18, 10, 2); rect(37, 18, 10, 2); }
    static const uint8_t glyphs[4][5] = {{5,5,7,5,5},{6,5,6,4,4},{7,4,6,4,7},{7,4,4,4,7}};
    int values[4] = {pet->hunger, pet->happiness, pet->energy, pet->cleanliness};
    for (int i = 0; i < 4; ++i) {
        int y = 9 + i * 13;
        label(y, glyphs[i]);
        rect(73, y, 52, 1); rect(73, y + 6, 52, 1);
        rect(73, y, 1, 7); rect(124, y, 1, 7);
        rect(75, y + 2, values[i] * 48 / 100, 3);
    }
}
static void display_task(void *unused)
{
    (void)unused;
    static const uint8_t window[] = {0x00,0x21,0,127,0x22,0,7};
    unsigned failures = 0;
    for (;;) {
        pet_state_t snapshot; pet_get_state(&snapshot); render(&snapshot);
        esp_err_t err = i2c_master_transmit(device, window, sizeof(window), 100);
        if (err == ESP_OK) err = i2c_master_transmit(device, frame, sizeof(frame), 100);
        if (err != ESP_OK && ++failures % 20 == 1) ESP_LOGW("display", "OLED transfer failed: %s", esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}
esp_err_t display_start(void)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(CONFIG_BYTEPET_OLED_SDA) || !GPIO_IS_VALID_OUTPUT_GPIO(CONFIG_BYTEPET_OLED_SCL) ||
        CONFIG_BYTEPET_OLED_SDA == CONFIG_BYTEPET_OLED_SCL || CONFIG_BYTEPET_OLED_SDA == CONFIG_BYTEPET_BUTTON_GPIO ||
        CONFIG_BYTEPET_OLED_SCL == CONFIG_BYTEPET_BUTTON_GPIO) return ESP_ERR_INVALID_ARG;
    i2c_master_bus_config_t config = {.i2c_port = -1, .sda_io_num = CONFIG_BYTEPET_OLED_SDA,
        .scl_io_num = CONFIG_BYTEPET_OLED_SCL, .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true};
    esp_err_t err = i2c_new_master_bus(&config, &bus);
    if (err != ESP_OK) return err;
    i2c_device_config_t part = {.device_address = CONFIG_BYTEPET_OLED_ADDRESS, .scl_speed_hz = 400000};
    err = i2c_master_bus_add_device(bus, &part, &device);
    static const uint8_t init[] = {0x00,0xae,0xd5,0x80,0xa8,0x3f,0xd3,0,0x40,0x8d,0x14,
        0x20,0,0xa1,0xc8,0xda,0x12,0x81,0x7f,0xd9,0xf1,0xdb,0x40,0xa4,0xa6,0xaf};
    if (err == ESP_OK) err = i2c_master_transmit(device, init, sizeof(init), 100);
    if (err == ESP_OK && xTaskCreate(display_task, "pet_oled", 3072, NULL, 3, NULL) != pdPASS) err = ESP_ERR_NO_MEM;
    if (err != ESP_OK) { if (device) i2c_master_bus_rm_device(device); i2c_del_master_bus(bus); }
    return err;
}
#else
esp_err_t display_start(void) { return ESP_OK; }
#endif
