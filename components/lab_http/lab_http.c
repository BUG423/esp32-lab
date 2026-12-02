#include "lab_http.h"
#include "sdkconfig.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

esp_err_t lab_http_read_body(httpd_req_t *req, char *out, size_t capacity)
{
    if (!out || capacity < 2 || req->content_len == 0 ||
        req->content_len >= capacity) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty or oversized body");
        return ESP_FAIL;
    }
    size_t received = 0;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, out + received, req->content_len - received);
        if (n <= 0) {
            httpd_resp_send_err(req, n == HTTPD_SOCK_ERR_TIMEOUT ?
                HTTPD_408_REQ_TIMEOUT : HTTPD_400_BAD_REQUEST, "incomplete body");
            return ESP_FAIL;
        }
        received += n;
    }
    out[received] = 0;
    if (memchr(out, 0, received)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "embedded NUL");
        return ESP_FAIL;
    }
    return ESP_OK;
}

cJSON *lab_http_read_json(httpd_req_t *req, size_t limit)
{
    if (req->content_len == 0 || req->content_len > limit) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty or oversized JSON");
        return NULL;
    }
    char *body = malloc(req->content_len + 1);
    if (!body) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
        return NULL;
    }
    if (lab_http_read_body(req, body, req->content_len + 1) != ESP_OK) {
        free(body);
        return NULL;
    }
    cJSON *root = cJSON_ParseWithOpts(body, NULL, true);
    free(body);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "expected JSON object");
        return NULL;
    }
    return root;
}

esp_err_t lab_http_send_json(httpd_req_t *req, cJSON *root)
{
    char *body = root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (!body) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, body);
    cJSON_free(body);
    return err;
}

#if CONFIG_HTTPD_WS_SUPPORT
typedef struct {
    httpd_handle_t server;
    char payload[];
} broadcast_t;

/* Each firmware has one dashboard server. The server lives for the device's
 * lifetime; stop callers must wait for pending work before httpd_stop. */
static atomic_bool s_pending;

static void broadcast_work(void *arg)
{
    broadcast_t *work = arg;
    int fds[16];
    size_t count = sizeof(fds) / sizeof(fds[0]);
    if (httpd_get_client_list(work->server, &count, fds) == ESP_OK) {
        httpd_ws_frame_t frame = {
            .type = HTTPD_WS_TYPE_TEXT, .final = true,
            .payload = (uint8_t *)work->payload, .len = strlen(work->payload),
        };
        for (size_t i = 0; i < count; ++i) {
            if (httpd_ws_get_fd_info(work->server, fds[i]) == HTTPD_WS_CLIENT_WEBSOCKET &&
                httpd_ws_send_frame_async(work->server, fds[i], &frame) != ESP_OK)
                httpd_sess_trigger_close(work->server, fds[i]);
        }
    }
    free(work);
    atomic_store(&s_pending, false);
}

esp_err_t lab_ws_broadcast(httpd_handle_t server, const char *payload)
{
    if (!server || !payload) return ESP_ERR_INVALID_ARG;
    if (atomic_exchange(&s_pending, true)) return ESP_ERR_TIMEOUT;
    size_t length = strlen(payload) + 1;
    broadcast_t *work = malloc(sizeof(*work) + length);
    if (!work) {
        atomic_store(&s_pending, false);
        return ESP_ERR_NO_MEM;
    }
    work->server = server;
    memcpy(work->payload, payload, length);
    esp_err_t err = httpd_queue_work(server, broadcast_work, work);
    if (err != ESP_OK) {
        free(work);
        atomic_store(&s_pending, false);
    }
    return err;
}
#else
esp_err_t lab_ws_broadcast(httpd_handle_t server, const char *payload)
{
    (void)server;
    (void)payload;
    return ESP_ERR_NOT_SUPPORTED;
}
#endif
