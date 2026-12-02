#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Only complete CR/LF-delimited lines count.  Echoes and partial URCs do not. */
int ml_at_terminal_result(const char *reply); /* 1=OK, -1=ERROR, 0=incomplete */
int ml_at_registration_status(const char *reply); /* -1=unavailable */
bool ml_at_mqtt_puback(const char *reply, int session);

#ifdef __cplusplus
}
#endif
