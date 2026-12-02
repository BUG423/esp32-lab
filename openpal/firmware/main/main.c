/** Hardware voice terminal: microphone, speaker and physical PTT. */
#include "nvs_flash.h"
#include "esp_log.h"
#include "board.h"
#include "pal_controller.h"
void app_main(void)
{
    /* Storage failure needs explicit recovery; preserve user data. */
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(board_init());
    ESP_ERROR_CHECK(pal_controller_start());
    ESP_LOGI("openpal", "Hardware terminal started; configure Wi-Fi and ASR before PTT");
}
