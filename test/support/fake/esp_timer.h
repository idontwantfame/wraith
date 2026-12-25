// Host stand-in: microseconds since boot from the suite's clock, and one periodic
// timer that the suite fires itself.
#pragma once

#include "Arduino.h"

#ifndef ESP_OK
#define ESP_OK 0
#endif

inline int64_t esp_timer_get_time() { return static_cast<int64_t>(g_nowMs) * 1000; }

struct esp_timer_create_args_t {
  void (*callback)(void*);
  void* arg;
  const char* name;
};
typedef struct FakeTimer* esp_timer_handle_t;
inline esp_timer_create_args_t g_timer = {};
inline uint64_t g_timerPeriodUs = 0;
inline int esp_timer_create(const esp_timer_create_args_t* args, esp_timer_handle_t*) {
  g_timer = *args;
  return ESP_OK;
}
inline int esp_timer_start_periodic(esp_timer_handle_t, uint64_t periodUs) {
  g_timerPeriodUs = periodUs;
  return ESP_OK;
}
