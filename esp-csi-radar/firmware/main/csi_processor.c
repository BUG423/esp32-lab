/** Incremental CSI amplitude statistics with timestamped experimental phase tracking. */
#include "csi_processor.h"
#include <math.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "sdkconfig.h"

static struct {
    float ring[CSI_WINDOW_LEN][CSI_MAX_SUBCARRIERS];
    double sum[CSI_MAX_SUBCARRIERS], square[CSI_MAX_SUBCARRIERS];
    int head, count, samples, carriers;
    float baseline, score, energy, breath;
    double calibration_energy;
    bool present;
    int dominant;
    float previous_phase, unwrapped, lp, hp;
    float phase[128];
    int64_t phase_ts[128], last_phase_ts, last_ts;
    int phase_head, phase_count;
    SemaphoreHandle_t lock;
} s;

static void reset_measurement(void)
{
    memset(s.ring, 0, sizeof(s.ring));
    memset(s.sum, 0, sizeof(s.sum));
    memset(s.square, 0, sizeof(s.square));
    s.head = s.count = s.carriers = 0;
    s.baseline = 0.01f;
    s.calibration_energy = 0;
    s.present = false;
    s.score = s.energy = s.breath = 0;
    s.dominant = -1;
    s.phase_count = s.phase_head = 0;
    s.previous_phase = s.unwrapped = s.lp = s.hp = 0;
    s.last_phase_ts = s.last_ts = 0;
}

esp_err_t csi_processor_init(void)
{
    s.lock = xSemaphoreCreateMutex();
    if (!s.lock) return ESP_ERR_NO_MEM;
    reset_measurement();
    return ESP_OK;
}

static void update_phase(float phase, int64_t ts)
{
    if (s.last_phase_ts && ts - s.last_phase_ts < 100000) return;
    if (!s.last_phase_ts || ts - s.last_phase_ts > 1000000) {
        s.previous_phase = phase;
        s.unwrapped = s.lp = s.hp = 0;
        s.phase_count = s.phase_head = 0;
        s.breath = 0;
    }
    float dt = s.last_phase_ts ? (ts - s.last_phase_ts) / 1000000.0f : 0.1f;
    s.unwrapped += remainderf(phase - s.previous_phase, 2 * (float)M_PI);
    s.previous_phase = phase;
    s.lp += (1 - expf(-2 * (float)M_PI * 0.5f * dt)) * (s.unwrapped - s.lp);
    s.hp += (1 - expf(-2 * (float)M_PI * 0.1f * dt)) * (s.lp - s.hp);
    s.phase[s.phase_head] = s.lp - s.hp;
    s.phase_ts[s.phase_head] = ts;
    s.phase_head = (s.phase_head + 1) % 128;
    if (s.phase_count < 128) s.phase_count++;
    s.last_phase_ts = ts;
    if (s.phase_count < 32) return;
    int start = (s.phase_head - s.phase_count + 128) % 128;
    int crossings = 0;
    for (int i = 1; i < s.phase_count; ++i) {
        int previous = (start + i - 1) % 128, current = (start + i) % 128;
        if (s.phase[previous] <= 0 && s.phase[current] > 0) crossings++;
    }
    float seconds = (ts - s.phase_ts[start]) / 1000000.0f;
    float bpm = seconds > 0 ? crossings * 60 / seconds : 0;
    s.breath = bpm >= 6 && bpm <= 40 ? bpm : 0;
}

void csi_processor_feed(const int8_t *buf, uint32_t len, int8_t rssi, int64_t ts_us)
{
    (void)rssi;
    if (!buf || len < 2 || !s.lock) return;
    int carriers = len / 2;
    if (carriers > CSI_MAX_SUBCARRIERS) carriers = CSI_MAX_SUBCARRIERS;
    xSemaphoreTake(s.lock, portMAX_DELAY);
    if (s.carriers && s.carriers != carriers) reset_measurement();
    if (s.last_ts && ts_us <= s.last_ts) {
        xSemaphoreGive(s.lock);
        return;
    }
    s.carriers = carriers;
    if (s.count < CSI_WINDOW_LEN) s.count++;
    float energy = 0, strongest = -1;
    int dominant = 0;
    for (int i = 0; i < carriers; ++i) {
        float value = hypotf(buf[2*i], buf[2*i+1]);
        double old = s.ring[s.head][i];
        s.ring[s.head][i] = value;
        s.sum[i] += value - old;
        s.square[i] += (double)value * value - old * old;
        double mean = s.sum[i] / s.count;
        energy += fmax(0, s.square[i] / s.count - mean * mean);
        if (value > strongest) { strongest = value; dominant = i; }
    }
    s.head = (s.head + 1) % CSI_WINDOW_LEN;
    s.samples++;
    s.energy = energy / carriers;
    s.last_ts = ts_us;
    const float threshold = CONFIG_CSI_RADAR_PRESENCE_THRESHOLD_X100 / 100.0f;
    if (s.count < CSI_WINDOW_LEN) {
        s.calibration_energy += s.energy;
        s.baseline = fmaxf(0.01f, s.calibration_energy / s.count);
    } else {
        float ratio = s.energy / s.baseline;
        if (ratio >= threshold) s.present = true;
        else if (ratio < threshold * 0.7f) s.present = false;
        if (!s.present) s.baseline = fmaxf(0.01f, s.baseline +
            CONFIG_CSI_RADAR_BASELINE_ALPHA_X1000 / 1000.0f * (s.energy - s.baseline));
        s.score = fminf(1, fmaxf(0, (ratio - 1) / (threshold * 2)));
        if (s.dominant < 0) s.dominant = dominant;
        update_phase(atan2f(buf[2*s.dominant], buf[2*s.dominant+1]), ts_us);
    }
    xSemaphoreGive(s.lock);
}

void csi_processor_get_frame(csi_frame_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s.lock) { out->stale = true; out->calibrating = true; return; }
    xSemaphoreTake(s.lock, portMAX_DELAY);
    for (int i = 0; i < s.carriers && s.count; ++i) {
        double mean = s.sum[i] / s.count;
        out->subcarrier_amp[i] = mean;
        out->subcarrier_var[i] = fmax(0, s.square[i] / s.count - mean * mean);
    }
    out->motion_energy = s.energy;
    out->baseline = s.baseline;
    out->presence_score = s.score;
    out->calibrating = s.count < CSI_WINDOW_LEN;
    out->sample_count = s.samples;
    out->ts_us = s.last_ts;
    out->stale = !s.last_ts || esp_timer_get_time() - s.last_ts > 2000000;
    out->present = !out->stale && s.present;
    out->breath_bpm = out->stale ? 0 : s.breath;
    xSemaphoreGive(s.lock);
}

void csi_processor_recalibrate(void)
{
    if (!s.lock) return;
    xSemaphoreTake(s.lock, portMAX_DELAY);
    reset_measurement();
    xSemaphoreGive(s.lock);
}
