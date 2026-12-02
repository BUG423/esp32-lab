#ifndef TEST_IDF_TYPES_H
#define TEST_IDF_TYPES_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
typedef uint32_t TickType_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_INVALID_STATE 0x103
#define portMAX_DELAY UINT32_MAX
#endif
