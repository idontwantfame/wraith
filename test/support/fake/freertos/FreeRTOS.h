// Host stand-in: the suites run on one thread, so locks and critical sections
// have nothing to do.
#pragma once

#include <cstdint>

struct portMUX_TYPE {
  int unused;
};
#define portMUX_INITIALIZER_UNLOCKED {0}
#define portENTER_CRITICAL(mux) ((void)(mux))
#define portEXIT_CRITICAL(mux) ((void)(mux))
#define portMAX_DELAY 0xffffffffu
#define pdTRUE 1
#define pdPASS 1

typedef unsigned int UBaseType_t;
typedef int BaseType_t;
typedef void* TaskHandle_t;
typedef void (*TaskFunction_t)(void*);
#define pdMS_TO_TICKS(ms) (ms)
