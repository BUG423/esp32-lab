#pragma once
#include <stdbool.h>
/* Portable policy: no GPIO, RTOS, transport or cloud dependency. */
typedef enum { PAL_OFFLINE, PAL_READY, PAL_RECORDING, PAL_WAITING, PAL_PLAYING } pal_state_t;
typedef enum { PAL_CONNECTED, PAL_DISCONNECTED, PAL_PRESS, PAL_RELEASE,
               PAL_REPLY, PAL_FINISHED, PAL_FAILURE } pal_event_t;
pal_state_t pal_state_next(pal_state_t state, pal_event_t event);
