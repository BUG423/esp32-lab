/**
 * Optical PHY — drive an LED as transmitter, read it as photodiode.
 *
 * Wiring (per node):
 *
 *   TX:  GPIO ──[220Ω]──|>|── GND        (LED anode via resistor)
 *   RX:  ADC GPIO ───────|>|── GND       (same LED, or a second LED)
 *
 * The LED in reverse (or photovoltaic) mode produces a small voltage
 * proportional to incident light. We sample it with the ADC and compare
 * against an adaptive threshold.
 *
 * Encoding: Manchester (self-clocking, DC-balanced).
 *   bit '1' = HIGH half, LOW half
 *   bit '0' = LOW  half, HIGH half
 */

#include <string.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "driver/rmt_encoder.h"
#include "sdkconfig.h"

#include "optical.h"
#include "protocol.h"

static const char *TAG = "optical";

static SemaphoreHandle_t s_phy_lock;
static rmt_channel_handle_t s_tx_channel;
static rmt_encoder_handle_t s_tx_encoder;
static bool s_rx_synced;
static int64_t s_next_bit_us;
static int s_tx_gpio = -1;
static int s_rx_gpio = -1;
static int s_baud = 250;

static adc_oneshot_unit_handle_t s_adc = NULL;
static adc_channel_t s_adc_ch;
static adc_unit_t s_adc_unit;

static atomic_bool s_tx_mode;
static _Atomic(float) s_noise_floor;
static atomic_uint s_rx_errors;
static portMUX_TYPE s_scope_lock = portMUX_INITIALIZER_UNLOCKED;
static optical_frame_cb_t s_frame_cb = NULL;

/* ring of raw samples for the web scope */
#define SCOPE_LEN 128
static int16_t s_scope[SCOPE_LEN];
static int s_scope_idx = 0;

static inline int64_t half_period_us(void)
{
    /* Manchester: 2 halves per bit */
    return 1000000LL / (s_baud * 2);
}

/* ------------------------------------------------------------------ */
/* ADC helpers                                                         */
/* ------------------------------------------------------------------ */

static int read_adc(void)
{
    int raw = 0;
    if (s_adc) {
        adc_oneshot_read(s_adc, s_adc_ch, &raw);
    }
    return raw;
}

static void scope_push(int v)
{
    portENTER_CRITICAL(&s_scope_lock);
    s_scope[s_scope_idx] = (int16_t)v;
    s_scope_idx = (s_scope_idx + 1) % SCOPE_LEN;
    portEXIT_CRITICAL(&s_scope_lock);
}

/* ------------------------------------------------------------------ */
/* Mode switching                                                      */
/* ------------------------------------------------------------------ */

void optical_set_mode_tx(void)
{
    if (s_tx_gpio < 0) return;
    gpio_set_direction(s_tx_gpio, GPIO_MODE_OUTPUT);
    gpio_set_level(s_tx_gpio, 0);
    s_tx_mode = true;
}

void optical_set_mode_rx(void)
{
    if (s_tx_gpio >= 0) {
        /* release the line so the LED can act as sensor */
        gpio_set_level(s_tx_gpio, 0);
    }
    s_tx_mode = false;
}

/* ------------------------------------------------------------------ */
/* TX                                                                  */
/* ------------------------------------------------------------------ */

int optical_send(const uint8_t *data, int len)
{
    if (!data || len <= 0 || len > GL_MAX_PAYLOAD + 5 || !s_phy_lock) return -1;
    size_t count = (size_t)len * 8;
    rmt_symbol_word_t *symbols = calloc(count, sizeof(*symbols));
    if (!symbols) return -1;
    for (size_t i = 0; i < count; ++i) {
        unsigned bit = (data[i / 8] >> (7 - i % 8)) & 1;
        symbols[i].level0 = bit;
        symbols[i].level1 = !bit;
        symbols[i].duration0 = half_period_us();
        symbols[i].duration1 = half_period_us();
    }
    if (xSemaphoreTake(s_phy_lock, pdMS_TO_TICKS(10000)) != pdTRUE) {
        free(symbols);
        return -1;
    }
    optical_set_mode_tx();
    rmt_transmit_config_t config = { .flags.eot_level = 0 };
    esp_err_t err = rmt_transmit(s_tx_channel, s_tx_encoder, symbols,
                               count * sizeof(*symbols), &config);
    if (err == ESP_OK) err = rmt_tx_wait_all_done(s_tx_channel, len * 8000 / s_baud + 1000);
    if (err != ESP_OK) {
        /* Cancel DMA/ISR use of symbols before releasing its storage. */
        rmt_disable(s_tx_channel);
        rmt_enable(s_tx_channel);
    }
    optical_set_mode_rx();
    s_rx_synced = false;
    xSemaphoreGive(s_phy_lock);
    free(symbols);
    return err == ESP_OK ? len : -1;
}

esp_err_t optical_send_byte(uint8_t byte)
{
    return optical_send(&byte, 1) == 1 ? ESP_OK : ESP_FAIL;
}

/* ------------------------------------------------------------------ */
/* RX                                                                  */
/* ------------------------------------------------------------------ */

/**
 * Sample the ADC quickly and estimate a bit using Manchester:
 * compare first half vs second half of the bit period.
 */
/* Preamble starts HIGH from an idle LOW line. Once synchronized, retain
 * bit timing across bytes; waiting for an edge on every bit loses alignment. */
static void wait_until(int64_t deadline)
{
    int64_t remaining;
    while ((remaining = deadline - esp_timer_get_time()) > 0) {
        if (remaining > (int64_t)portTICK_PERIOD_MS * 1000 + 1000) vTaskDelay(1);
    }
}

int optical_recv_byte(uint8_t *out, int32_t timeout_us)
{
    if (!out || timeout_us <= 0 || !s_adc || s_tx_mode) return -1;
    const int64_t half = half_period_us();
    if (!s_rx_synced) {
        int64_t deadline = esp_timer_get_time() + timeout_us;
        int threshold = (int)s_noise_floor + 80;
        bool low_seen = read_adc() < threshold;
        while (esp_timer_get_time() < deadline) {
            int value = read_adc();
            scope_push(value);
            if (value < threshold) low_seen = true;
            else if (low_seen) {
                s_next_bit_us = esp_timer_get_time();
                s_rx_synced = true;
                break;
            }
        }
        if (!s_rx_synced) return 0;
    }
    if (esp_timer_get_time() - s_next_bit_us > half / 2) {
        s_rx_synced = false;
        return -1;
    }
    uint8_t byte = 0;
    for (int i = 0; i < 8; ++i) {
        wait_until(s_next_bit_us + half / 2);
        int first = read_adc();
        wait_until(s_next_bit_us + half + half / 2);
        int second = read_adc();
        scope_push(first);
        scope_push(second);
        if (abs(first - second) < 40) { s_rx_synced = false; return -1; }
        byte = (byte << 1) | (first > second);
        s_next_bit_us += half * 2;
    }
    wait_until(s_next_bit_us); /* Complete the last bit before turnaround. */
    *out = byte;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Stats                                                               */
/* ------------------------------------------------------------------ */

void optical_calibrate(void)
{
    if (!s_phy_lock || xSemaphoreTake(s_phy_lock, pdMS_TO_TICKS(10000)) != pdTRUE) return;
    optical_set_mode_rx();
    s_rx_synced = false;
    int64_t t0 = esp_timer_get_time();
    double sum = 0;
    int n = 0;
    while (esp_timer_get_time() - t0 < 200000) { /* 200 ms */
        sum += read_adc();
        n++;
    }
    s_noise_floor = n ? (float)(sum / n) : 0.f;
    xSemaphoreGive(s_phy_lock);
    ESP_LOGI(TAG, "calibrated noise floor = %.1f", s_noise_floor);
}

void optical_get_stats(optical_stats_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    portENTER_CRITICAL(&s_scope_lock);
    memcpy(out->level, s_scope, sizeof(s_scope));
    portEXIT_CRITICAL(&s_scope_lock);
    out->rx_errors = atomic_load(&s_rx_errors);
    /* Dashboard reads a snapshot; it must never reconfigure a transmitting PHY. */
    int mn = 4095, mx = 0;
    double sum = 0, sum2 = 0;
    int n = SCOPE_LEN;
    for (int i = 0; i < n; ++i) {
        int value = out->level[i];
        if (value < mn) mn = value;
        if (value > mx) mx = value;
        sum += value;
        sum2 += (double)value * value;
    }
    double mean = sum / n;
    float std = sqrtf(fmaxf(0, sum2 / n - mean * mean));
    out->count = SCOPE_LEN;
    out->noise_floor = s_noise_floor;
    out->signal = (float)(mx - mn);
    out->snr_db = std > 0.01f ? 20.f * log10f((out->signal + 1.f) / (std + 1.f)) : 0.f;
    int q = (int)(out->signal * 0.25f);
    out->rssi_like = q > 100 ? 100 : (q < 0 ? 0 : q);
}

/* ------------------------------------------------------------------ */
/* RX task with preamble hunt                                          */
/* ------------------------------------------------------------------ */

#define PREAMBLE_BYTE 0xAA
#define PREAMBLE_N    3

static int receive_frame(uint8_t *payload)
{
    uint8_t b;
    if (optical_recv_byte(&b, 2000) != 1 || b != PREAMBLE_BYTE) return 0;
    for (int i = 1; i < PREAMBLE_N; ++i)
        if (optical_recv_byte(&b, 50000) != 1 || b != PREAMBLE_BYTE) return 0;
    uint8_t len;
    if (optical_recv_byte(&len, 50000) != 1 || !len || len > GL_MAX_PAYLOAD) return 0;
    uint8_t checksum = 0, received;
    for (int i = 0; i < len; ++i) {
        if (optical_recv_byte(payload + i, 50000) != 1) return 0;
        checksum ^= payload[i];
    }
    if (optical_recv_byte(&received, 50000) != 1 || checksum != received) {
        s_rx_errors++;
        return 0;
    }
    return len;
}

static void rx_task(void *arg)
{
    (void)arg;
    uint8_t payload[GL_MAX_PAYLOAD];
    while (true) {
        xSemaphoreTake(s_phy_lock, portMAX_DELAY);
        s_rx_synced = false;
        int length = receive_frame(payload);
        xSemaphoreGive(s_phy_lock);
        /* Pairing can transmit an ACK, so callbacks run outside the PHY lock. */
        if (length && s_frame_cb) s_frame_cb(payload, length);
        vTaskDelay(1);
    }
}

esp_err_t optical_start_rx_task(optical_frame_cb_t cb)
{
    s_frame_cb = cb;
    return xTaskCreate(rx_task, "opt_rx", 4096, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ------------------------------------------------------------------ */
/* Init                                                                */
/* ------------------------------------------------------------------ */

esp_err_t optical_init(int tx_gpio, int rx_adc_gpio, int baud)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(tx_gpio) || tx_gpio == rx_adc_gpio || baud < 50 || baud > 2000) return ESP_ERR_INVALID_ARG;
    s_phy_lock = xSemaphoreCreateMutex();
    if (!s_phy_lock) return ESP_ERR_NO_MEM;
    s_tx_gpio = tx_gpio;
    s_rx_gpio = rx_adc_gpio;
    s_baud = baud > 0 ? baud : 250;

    /* TX pin */
    if (s_tx_gpio >= 0) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << s_tx_gpio,
            .mode = GPIO_MODE_OUTPUT,
        };
        gpio_config(&io);
        gpio_set_level(s_tx_gpio, 0);
    }

    rmt_tx_channel_config_t tx_config = {
        .gpio_num = s_tx_gpio, .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 1000000, .mem_block_symbols = 64, .trans_queue_depth = 1,
    };
    esp_err_t err = rmt_new_tx_channel(&tx_config, &s_tx_channel);
    if (err != ESP_OK) return err;
    rmt_copy_encoder_config_t encoder_config = {0};
    err = rmt_new_copy_encoder(&encoder_config, &s_tx_encoder);
    if (err != ESP_OK) return err;
    err = rmt_enable(s_tx_channel);
    if (err != ESP_OK) return err;

    /* RX ADC */
    if (s_rx_gpio >= 0) {
        ESP_ERROR_CHECK(adc_oneshot_io_to_channel(s_rx_gpio, &s_adc_unit, &s_adc_ch));
        if (s_adc_unit != ADC_UNIT_1) return ESP_ERR_INVALID_ARG;
        adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = s_adc_unit};
        ESP_ERROR_CHECK(adc_oneshot_new_unit(&ucfg, &s_adc));
        adc_oneshot_chan_cfg_t ccfg = {
            .bitwidth = ADC_BITWIDTH_DEFAULT,
            .atten = ADC_ATTEN_DB_12,
        };
        ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, s_adc_ch, &ccfg));
    }

    s_rx_errors = 0;
    s_noise_floor = 0;
    optical_calibrate();

    ESP_LOGI(TAG, "optical up  TX=GPIO%d  RX=GPIO%d  baud=%d",
             s_tx_gpio, s_rx_gpio, s_baud);
    return ESP_OK;
}
