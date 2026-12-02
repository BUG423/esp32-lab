#ifndef EH_TEST_FLASH_PARTITION_H
#define EH_TEST_FLASH_PARTITION_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct {
    uint32_t address;
    size_t size;
    const char *label;
    bool encrypted;
    void *flash_chip;
} esp_partition_t;
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_SUBTYPE_ANY 0xff
const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label);
esp_err_t esp_partition_read(const esp_partition_t *partition, size_t offset, void *out, size_t bytes);
esp_err_t esp_partition_write(const esp_partition_t *partition, size_t offset, const void *data, size_t bytes);
#endif
