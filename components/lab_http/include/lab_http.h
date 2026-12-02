#pragma once

#include "esp_http_server.h"
#include "cJSON.h"

/* Read the entire bounded body. On failure sends an HTTP error and closes
 * the connection: unread bytes must never become a subsequent request. */
esp_err_t lab_http_read_body(httpd_req_t *req, char *out, size_t capacity);
cJSON *lab_http_read_json(httpd_req_t *req, size_t limit);
/* Takes ownership of root, including on failure. */
esp_err_t lab_http_send_json(httpd_req_t *req, cJSON *root);
/* Copies payload and queues work on the HTTP server task. A bounded single
 * pending broadcast coalesces slow consumers instead of exhausting heap. */
esp_err_t lab_ws_broadcast(httpd_handle_t server, const char *payload);
