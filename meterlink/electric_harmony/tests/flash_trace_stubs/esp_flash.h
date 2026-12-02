#ifndef EH_TEST_FLASH_H
#define EH_TEST_FLASH_H
#include "esp_partition.h"
esp_err_t esp_flash_write(void *chip, const void *data, uint32_t address, size_t bytes);
#endif
