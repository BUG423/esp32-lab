/* Copyright (c) 2026 OpenHarmony Certification Project. Apache-2.0. */
#include "kvstore_env.h"
#include "adapter_lock.h"
#include <string.h>
#include <stdio.h>
#include "nvs_flash.h"
#include "nvs.h"
#define KV_SLOTS 32
static nvs_handle_t store;
static bool initialized;
static _Atomic(SemaphoreHandle_t) storage;
typedef struct { char key[MAX_KEY_LEN]; char value[MAX_VALUE_LEN]; } Record;
static int valid_key(const char *key)
{
    if (!key || !*key || strnlen(key, MAX_KEY_LEN) >= MAX_KEY_LEN) return 0;
    for (const char *p = key; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '.')) return 0;
    return 1;
}
int KVStoreInit(void)
{
    SemaphoreHandle_t lock = adapter_mutex(&storage);
    if (!lock) return EC_FAILURE;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (!initialized && nvs_flash_init() == ESP_OK && nvs_open("oh_kv", NVS_READWRITE, &store) == ESP_OK)
        initialized = true;
    int result = initialized ? EC_SUCCESS : EC_FAILURE;
    xSemaphoreGive(lock);
    return result; /* No implicit partition erasure. */
}
/* Full keys live in blobs; NVS names remain below its 15-character limit. */
static int find(const char *key, Record *record, char name[8], bool allocate)
{
    int free_slot = -1;
    for (int i = 0; i < KV_SLOTS; ++i) {
        snprintf(name, 8, "kv%02d", i);
        size_t size = sizeof(*record);
        esp_err_t err = nvs_get_blob(store, name, record, &size);
        if (err == ESP_ERR_NVS_NOT_FOUND) { if (free_slot < 0) free_slot = i; continue; }
        if (err != ESP_OK || size != sizeof(*record) || !memchr(record->key, 0, sizeof(record->key)) ||
            !memchr(record->value, 0, sizeof(record->value))) return EC_FAILURE;
        if (strcmp(record->key, key) == 0) return EC_SUCCESS;
    }
    if (!allocate || free_slot < 0) return EC_FAILURE;
    snprintf(name, 8, "kv%02u", (unsigned)free_slot % KV_SLOTS);
    memset(record, 0, sizeof(*record));
    return EC_SUCCESS;
}
int UtilsGetValue(const char *key, char *value, unsigned len)
{
    if (!valid_key(key) || !value || !len) return EC_INVALID_PARAM;
    if (KVStoreInit() != EC_SUCCESS) return EC_FAILURE;
    SemaphoreHandle_t lock = atomic_load(&storage);
    xSemaphoreTake(lock, portMAX_DELAY);
    Record record; char name[8]; int result = EC_FAILURE;
    if (find(key, &record, name, false) == EC_SUCCESS) {
        size_t size = strlen(record.value);
        if (len > size) { memcpy(value, record.value, size + 1); result = size; }
    }
    if (result == EC_FAILURE && strlen(key) <= 15) {
        size_t old_size = len;
        if (nvs_get_str(store, key, value, &old_size) == ESP_OK) result = old_size - 1;
    }
    xSemaphoreGive(lock);
    return result; /* String length on success, including the valid empty string. */
}
int UtilsSetValue(const char *key, const char *value)
{
    if (!valid_key(key) || !value || strnlen(value, MAX_VALUE_LEN) >= MAX_VALUE_LEN) return EC_INVALID_PARAM;
    if (KVStoreInit() != EC_SUCCESS) return EC_FAILURE;
    SemaphoreHandle_t lock = atomic_load(&storage);
    xSemaphoreTake(lock, portMAX_DELAY);
    Record record; char name[8]; int result = EC_FAILURE;
    if (find(key, &record, name, true) == EC_SUCCESS) {
        memset(&record, 0, sizeof(record));
        strcpy(record.key, key); strcpy(record.value, value);
        if (nvs_set_blob(store, name, &record, sizeof(record)) == ESP_OK && nvs_commit(store) == ESP_OK)
            result = EC_SUCCESS;
    }
    xSemaphoreGive(lock);
    return result;
}
int UtilsDeleteValue(const char *key)
{
    if (!valid_key(key)) return EC_INVALID_PARAM;
    if (KVStoreInit() != EC_SUCCESS) return EC_FAILURE;
    SemaphoreHandle_t lock = atomic_load(&storage);
    xSemaphoreTake(lock, portMAX_DELAY);
    Record record; char name[8]; int result = EC_FAILURE;
    bool removed = find(key, &record, name, false) == EC_SUCCESS && nvs_erase_key(store, name) == ESP_OK;
    if (strlen(key) <= 15 && nvs_erase_key(store, key) == ESP_OK) removed = true;
    if (removed && nvs_commit(store) == ESP_OK) result = EC_SUCCESS;
    xSemaphoreGive(lock);
    return result;
}
int UtilsClearValues(void)
{
    if (KVStoreInit() != EC_SUCCESS) return EC_FAILURE;
    SemaphoreHandle_t lock = atomic_load(&storage);
    xSemaphoreTake(lock, portMAX_DELAY);
    int result = nvs_erase_all(store) == ESP_OK && nvs_commit(store) == ESP_OK ? EC_SUCCESS : EC_FAILURE;
    xSemaphoreGive(lock);
    return result;
}
