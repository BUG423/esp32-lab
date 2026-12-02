#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool raw;
    bool pressed;
    uint64_t changed_ms;
    uint64_t pressed_ms;
} lab_button_t;

/* Call at any polling interval. Returns +1 on stable press, -1 on release. */
static inline int lab_button_update(lab_button_t *button, bool raw,
                                    uint64_t now_ms, uint32_t debounce_ms)
{
    if (raw != button->raw) {
        button->raw = raw;
        button->changed_ms = now_ms;
    }
    if (raw == button->pressed || now_ms - button->changed_ms < debounce_ms)
        return 0;
    button->pressed = raw;
    if (raw) button->pressed_ms = now_ms;
    return raw ? 1 : -1;
}
