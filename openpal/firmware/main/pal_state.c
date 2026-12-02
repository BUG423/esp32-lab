#include "pal_state.h"
pal_state_t pal_state_next(pal_state_t state, pal_event_t event)
{
    if (event == PAL_DISCONNECTED) return PAL_OFFLINE;
    if (event == PAL_CONNECTED) return PAL_READY;
    if (state == PAL_OFFLINE) return state;
    switch (event) {
    case PAL_PRESS: return PAL_RECORDING;
    case PAL_RELEASE: return state == PAL_RECORDING ? PAL_WAITING : state;
    case PAL_REPLY: return state == PAL_RECORDING ? state : PAL_PLAYING;
    case PAL_FINISHED: return state == PAL_PLAYING ? PAL_READY : state;
    case PAL_FAILURE: return PAL_READY;
    default: return state;
    }
}
