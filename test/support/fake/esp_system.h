// Host stand-in: a suite sets why the controller "started".
#pragma once

#include <cstdint>

typedef enum {
  ESP_RST_UNKNOWN,
  ESP_RST_POWERON,
  ESP_RST_EXT,
  ESP_RST_SW,
  ESP_RST_PANIC,
  ESP_RST_INT_WDT,
  ESP_RST_TASK_WDT,
  ESP_RST_WDT,
  ESP_RST_BROWNOUT,
} esp_reset_reason_t;

inline esp_reset_reason_t g_resetReason = ESP_RST_POWERON;
inline esp_reset_reason_t esp_reset_reason() { return g_resetReason; }
inline uint32_t esp_get_free_heap_size() { return 120000; }
inline uint32_t esp_get_minimum_free_heap_size() { return 90000; }
inline const char* g_abortReason = nullptr;
inline void esp_system_abort(const char* why) { g_abortReason = why; }  // the real one resets
