#ifndef ML_TEST_NVS_FLASH_H
#define ML_TEST_NVS_FLASH_H
#include "esp_err.h"
esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_deinit(void);
esp_err_t nvs_flash_init_partition(const char *label);
esp_err_t nvs_flash_deinit_partition(const char *label);
esp_err_t nvs_flash_erase(void);
esp_err_t nvs_flash_erase_partition(const char *label);
#endif
