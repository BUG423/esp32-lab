#ifndef ML_TEST_NVS_FREERTOS_H
#define ML_TEST_NVS_FREERTOS_H
#include <stdint.h>
typedef uint32_t TickType_t;
/* Match this project's configured 1000 Hz tick. */
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#endif
