#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

void stream_buffer_init(QueueHandle_t events, const char *device_id, uint32_t boot_id,
                        void (*release_pins)(void));
bool stream_buffer_console(const char *line);
bool stream_buffer_busy(void);
