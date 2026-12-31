// Host tests only: the test sets the clock.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
extern uint32_t shimBootMs;
typedef uint32_t absolute_time_t;
static inline absolute_time_t get_absolute_time(void) { return shimBootMs; }
static inline uint32_t to_ms_since_boot(absolute_time_t t) { return t; }
#ifdef __cplusplus
}
#endif
