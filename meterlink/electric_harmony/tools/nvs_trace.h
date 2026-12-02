/* Project-local diagnostic overlay for ESP-IDF 5.5.1 nvs_internal.h.
 * It preserves the normal error-return contract and adds failure location.
 * No shared ESP-IDF source or persistent storage format is modified. */
#ifndef NVS_INTERNAL_H
#define NVS_INTERNAL_H
#include "esp_log.h"
#define NVS_ASSERT_OR_RETURN(condition, retcode) do { \
    if (!(condition)) { \
        ESP_LOGE("ml_nvs_trace","%s:%d condition=%s",__FILE__,__LINE__,#condition); \
        return (retcode); \
    } \
} while (0)
#endif
