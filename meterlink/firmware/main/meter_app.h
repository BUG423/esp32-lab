#pragma once
#include "esp_err.h"
#include "meter_read.h"
#include "meter_queue.h"

#define ML_MAX_POINTS 8
typedef struct {
    char name[32], unit[12];
    int scale;
    meter_read_spec_t spec;
} ml_point_t;
typedef struct {
    bool enabled, infrared;
    char id[32], revision[24];
    int baud, parity, stop_bits, timeout_ms, retries;
    unsigned wake_bytes;
    size_t count;
    ml_point_t points[ML_MAX_POINTS];
} ml_profile_t;
typedef struct {
    uint32_t version;
    int32_t status;
    int64_t sampled_at; /* zero means no valid UTC */
    uint64_t value;
    uint8_t point, value_valid, time_quality, exception;
    uint16_t raw_len;
    uint8_t raw[250];
    char profile_revision[24], meter_id[32];
    char point_name[32], unit[12];
    int32_t scale;
    uint8_t protocol, infrared;
} ml_record_t;

esp_err_t ml_profile_load(ml_profile_t *p);
esp_err_t ml_bus_init(const ml_profile_t *p);
esp_err_t ml_bus_poll(const ml_profile_t *p, size_t point, ml_record_t *record);
void ml_bus_power(bool on);
void ml_bus_monitor(void);
esp_err_t ml_store_init(void);
esp_err_t ml_store_append(const ml_record_t *r);
meter_queue_result_t ml_store_peek(uint64_t *seq, ml_record_t *r);
esp_err_t ml_store_ack(uint64_t seq);
size_t ml_store_pending(void);
const char *ml_device_id(void);
const char *ml_stream_id(void);
esp_err_t ml_network_init(void);
esp_err_t ml_network_connect(unsigned timeout_s);
void ml_network_disconnect(void);
esp_err_t ml_upload_window(unsigned timeout_s);
esp_err_t ml_time_init(void);
int64_t ml_time_now(uint8_t *quality);
void ml_time_sync(void);
