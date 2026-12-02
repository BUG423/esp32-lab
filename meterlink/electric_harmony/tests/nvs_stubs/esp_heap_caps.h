#ifndef ML_TEST_ESP_HEAP_H
#define ML_TEST_ESP_HEAP_H
#include <stdlib.h>
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
static inline void *heap_caps_malloc(size_t bytes, unsigned caps)
{ (void)caps; return malloc(bytes); }
static inline void heap_caps_free(void *pointer) { free(pointer); }
#endif
