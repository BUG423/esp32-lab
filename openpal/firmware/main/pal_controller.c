/** One task owns state. Driver callbacks only enqueue bounded events. */
#include "pal_controller.h"
#include "pal_state.h"
#include "board.h"
#include "audio.h"
#include "ws_client.h"
#include "wifi_manager.h"
#include "lab_button.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    ws_client_event_t event;
    unsigned generation;
    void *owned;
    char text[256];
} queued_event_t;
static QueueHandle_t s_events;
static atomic_bool s_recording;
static atomic_uint s_generation;
static atomic_bool s_overflow;
static pal_state_t s_state = PAL_OFFLINE;
static bool s_accept_audio;
#define PLAYBACK_DONE_EVENT 100

static esp_err_t capture_sink(const uint8_t *pcm, size_t len, void *ctx)
{
    (void)ctx;
    return s_recording ? ws_client_send_binary(pcm, len) : ESP_ERR_INVALID_STATE;
}
static void playback_done(void *ctx)
{
    (void)ctx;
    queued_event_t item = {.event.type = PLAYBACK_DONE_EVENT, .generation = atomic_load(&s_generation)};
    if (xQueueSend(s_events, &item, 0) != pdTRUE) s_overflow = true;
}
static void on_event(const ws_client_event_t *event, void *ctx)
{
    (void)ctx;
    queued_event_t item = {.event = *event, .generation = atomic_load(&s_generation)};
    const char *text = event->state ? event->state : event->text;
    if (text) strlcpy(item.text, text, sizeof(item.text));
    item.event.text = item.event.state = NULL;
    if (event->data_len) {
        if (event->data_len > 4096 || !(item.owned = malloc(event->data_len))) {
            s_overflow = true;
            return;
        }
        memcpy(item.owned, event->data, event->data_len);
        item.event.data = item.owned;
    }
    if (xQueueSend(s_events, &item, pdMS_TO_TICKS(500)) != pdTRUE) {
        free(item.owned);
        s_overflow = true;
    }
}
static void stop_capture(bool finish)
{
    s_recording = false;
    audio_capture_stop();
    if (finish) ws_client_send_audio_end();
}
static void cancel_turn(void)
{
    atomic_fetch_add(&s_generation, 1);
    ws_client_send_interrupt();
    stop_capture(false);
    s_accept_audio = false;
    audio_playback_abort();
    board_set_led(false);
}
static void process_event(queued_event_t *item)
{
    ws_client_event_t *event = &item->event;
    if (item->generation != atomic_load(&s_generation) &&
        (event->type == WS_CLIENT_EVENT_REPLY_START || event->type == WS_CLIENT_EVENT_AUDIO ||
         event->type == WS_CLIENT_EVENT_REPLY_END || (int)event->type == PLAYBACK_DONE_EVENT)) return;
    switch ((int)event->type) {
    case WS_CLIENT_EVENT_CONNECTED:
        s_state = pal_state_next(s_state, PAL_CONNECTED);
        break;
    case WS_CLIENT_EVENT_DISCONNECTED:
        cancel_turn();
        s_state = pal_state_next(s_state, PAL_DISCONNECTED);
        break;
    case WS_CLIENT_EVENT_REPLY_START:
        if (s_state == PAL_RECORDING || s_state == PAL_OFFLINE) break;
        s_state = pal_state_next(s_state, PAL_REPLY);
        s_accept_audio = event->audio_bytes > 0 && audio_playback_start(event->sample_rate) == ESP_OK;
        board_set_led(s_accept_audio);
        ESP_LOGI("pal", "reply: %s", item->text);
        break;
    case WS_CLIENT_EVENT_AUDIO:
        if (s_accept_audio && audio_playback_write(event->data, event->data_len, pdMS_TO_TICKS(200)) != ESP_OK)
            s_overflow = true;
        break;
    case WS_CLIENT_EVENT_REPLY_END:
        if (s_accept_audio) audio_playback_finish();
        else if (s_state == PAL_PLAYING) {
            ws_client_send_playback_done();
            s_state = pal_state_next(s_state, PAL_FINISHED);
        }
        break;
    case PLAYBACK_DONE_EVENT:
        if (s_state == PAL_PLAYING) {
            s_accept_audio = false;
            board_set_led(false);
            s_state = pal_state_next(s_state, PAL_FINISHED);
            ws_client_send_playback_done();
        }
        break;
    case WS_CLIENT_EVENT_ERROR:
        ESP_LOGW("pal", "%s", item->text);
        cancel_turn();
        s_state = pal_state_next(s_state, PAL_FAILURE);
        break;
    case WS_CLIENT_EVENT_LED:
        board_set_led(event->led_on);
        break;
    default: break;
    }
}
static void controller_task(void *arg)
{
    (void)arg;
    lab_button_t button = {0};
    uint64_t recording_started = 0;
    queued_event_t item;
    for (;;) {
        if (atomic_exchange(&s_overflow, false)) {
            ESP_LOGW("pal", "audio queue overrun; cancelling turn");
            cancel_turn();
            s_state = pal_state_next(s_state, PAL_FAILURE);
        }
        if (xQueueReceive(s_events, &item, pdMS_TO_TICKS(10)) == pdTRUE) {
            process_event(&item);
            free(item.owned);
        }
        uint64_t now = esp_timer_get_time() / 1000;
        int edge = lab_button_update(&button, board_ptt_pressed(), now, 40);
        if (edge == 1 && ws_client_is_connected()) {
            cancel_turn();
            if (ws_client_send_audio_start(CONFIG_OPENPAL_INPUT_SAMPLE_RATE) == ESP_OK) {
                s_recording = true;
                if (audio_capture_start(capture_sink, NULL) == ESP_OK) {
                    s_state = pal_state_next(s_state, PAL_PRESS);
                    recording_started = now;
                    board_set_led(true);
                } else stop_capture(true);
            }
        }
        if (s_recording && (edge == -1 || now - recording_started >=
            CONFIG_OPENPAL_MAX_UTTERANCE_SECONDS * 1000 - 200)) {
            stop_capture(true);
            s_state = pal_state_next(s_state, PAL_RELEASE);
            board_set_led(false);
        }
    }
}
esp_err_t pal_controller_start(void)
{
    s_events = xQueueCreate(8, sizeof(queued_event_t));
    if (!s_events) return ESP_ERR_NO_MEM;
    ESP_ERROR_CHECK(audio_init());
    audio_set_playback_done_callback(playback_done, NULL);
    if (xTaskCreate(controller_task, "pal_control", 6144, NULL, 6, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;
    esp_err_t err = wifi_manager_start();
    if (err != ESP_OK) ESP_LOGW("pal", "Wi-Fi pending; reconnect continues in background");
    return ws_client_start(CONFIG_OPENPAL_SERVER_URI, on_event, NULL);
}
