/**
 * HTTP + WebSocket for macro configuration.
 */

#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "cJSON.h"
#include "lab_http.h"

#include "macros.h"
#include "bt_hid.h"
#include "wifi_manager.h"

static const char *TAG = "web";

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_end");

static httpd_handle_t s_srv = NULL;

static cJSON *macros_json(void)
{
    cJSON *arr = cJSON_CreateArray();
    int n = macros_count();
    for (int i = 0; i < n; i++) {
        macro_t m;
        macros_get(i, &m);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "idx", i);
        cJSON_AddStringToObject(o, "name", m.name);
        cJSON_AddNumberToObject(o, "modifier", m.modifier);
        cJSON_AddStringToObject(o, "text", m.text);
        cJSON_AddNumberToObject(o, "consumer", m.consumer);
        cJSON *keys = cJSON_CreateArray();
        for (int k = 0; k < m.nkeys; k++) {
            cJSON_AddItemToArray(keys, cJSON_CreateNumber(m.keys[k]));
        }
        cJSON_AddItemToObject(o, "keys", keys);
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "json");
    httpd_resp_set_type(req, "application/json");
    esp_err_t e = httpd_resp_send(req, out, HTTPD_RESP_USE_STRLEN);
    free(out);
    return e;
}

static esp_err_t root_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, (const char *)index_html_start, index_html_end - index_html_start);
}

static esp_err_t api_macros(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddItemToObject(root, "macros", macros_json());
    cJSON_AddNumberToObject(root, "layer", macros_get_layer());
    cJSON_AddNumberToObject(root, "layers", MACRO_LAYERS);
    cJSON_AddBoolToObject(root, "connected", bt_hid_is_connected());
    cJSON_AddStringToObject(root, "ip", wifi_manager_get_ip());
    return send_json(req, root);
}

static bool json_index(cJSON *root, const char *key, int max, int *out)
{
    cJSON *value = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!cJSON_IsNumber(value) || value->valuedouble != value->valueint ||
        value->valueint < 0 || value->valueint >= max) return false;
    *out = value->valueint;
    return true;
}

static esp_err_t api_layer(httpd_req_t *req)
{
    cJSON *root = lab_http_read_json(req, 64);
    if (!root) return ESP_FAIL;
    int layer;
    bool valid = json_index(root, "layer", MACRO_LAYERS, &layer);
    cJSON_Delete(root);
    if (!valid) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid layer");
    esp_err_t result = macros_set_layer(layer);
    root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", result == ESP_OK);
    cJSON_AddNumberToObject(root, "layer", macros_get_layer());
    return lab_http_send_json(req, root);
}

static esp_err_t api_run(httpd_req_t *req)
{
    cJSON *root = lab_http_read_json(req, 64);
    if (!root) return ESP_FAIL;
    int idx = -1;
    bool valid = json_index(root, "idx", MACRO_SLOTS, &idx);
    cJSON_Delete(root);
    if (!valid) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid macro index");
    esp_err_t err = macros_run(idx);
    root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", err == ESP_OK);
    if (err != ESP_OK) cJSON_AddStringToObject(root, "error", esp_err_to_name(err));
    return lab_http_send_json(req, root);
}

static esp_err_t api_set(httpd_req_t *req)
{
    cJSON *root = lab_http_read_json(req, 1024);
    if (!root) return ESP_FAIL;
    macro_t macro = {0};
    int idx = -1, number = 0;
    bool valid = json_index(root, "idx", MACRO_SLOTS, &idx);
    cJSON *name = cJSON_GetObjectItemCaseSensitive(root, "name");
    cJSON *text = cJSON_GetObjectItemCaseSensitive(root, "text");
    cJSON *keys = cJSON_GetObjectItemCaseSensitive(root, "keys");
    valid = valid && cJSON_IsString(name) && strlen(name->valuestring) < sizeof(macro.name);
    if (valid) strlcpy(macro.name, name->valuestring, sizeof(macro.name));
    if (text) {
        valid = valid && cJSON_IsString(text) && strlen(text->valuestring) < sizeof(macro.text);
        if (valid) {
            strlcpy(macro.text, text->valuestring, sizeof(macro.text));
            /* HID text uses a US ASCII keyboard layout. */
            for (const unsigned char *p = (void *)macro.text; *p; ++p)
                if (*p > 126 || (*p < 32 && *p != 9 && *p != 10)) valid = false;
        }
    }
    if (cJSON_GetObjectItemCaseSensitive(root, "modifier")) {
        bool ok = json_index(root, "modifier", 256, &number);
        valid = valid && ok;
        if (ok) macro.modifier = number;
    }
    if (cJSON_GetObjectItemCaseSensitive(root, "consumer")) {
        bool ok = json_index(root, "consumer", 0x23D, &number);
        valid = valid && ok;
        if (ok) macro.consumer = number;
    }
    if (keys) {
        valid = valid && cJSON_IsArray(keys) && cJSON_GetArraySize(keys) <= 6;
        if (valid) {
            cJSON *key;
            cJSON_ArrayForEach(key, keys) {
                if (!cJSON_IsNumber(key) || key->valuedouble != key->valueint ||
                    key->valueint < 0 || key->valueint > 0x65) { valid = false; break; }
                macro.keys[macro.nkeys++] = key->valueint;
            }
        }
    }
    cJSON_Delete(root);
    if (!valid) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid macro fields");
    esp_err_t err = macros_set(idx, &macro);
    root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", err == ESP_OK);
    if (err != ESP_OK) cJSON_AddStringToObject(root, "error", esp_err_to_name(err));
    return lab_http_send_json(req, root);
}

esp_err_t web_server_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    ESP_ERROR_CHECK(httpd_start(&s_srv, &cfg));

    const httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = root_get};
    const httpd_uri_t macros = {.uri = "/api/macros", .method = HTTP_GET, .handler = api_macros};
    const httpd_uri_t run = {.uri = "/api/run", .method = HTTP_POST, .handler = api_run};
    const httpd_uri_t set = {.uri = "/api/set", .method = HTTP_POST, .handler = api_set};
    const httpd_uri_t layer = {.uri = "/api/layer", .method = HTTP_POST, .handler = api_layer};

    httpd_register_uri_handler(s_srv, &root);
    httpd_register_uri_handler(s_srv, &macros);
    httpd_register_uri_handler(s_srv, &run);
    httpd_register_uri_handler(s_srv, &set);
    httpd_register_uri_handler(s_srv, &layer);

    ESP_LOGI(TAG, "config UI on http://%s/", wifi_manager_get_ip());
    return ESP_OK;
}