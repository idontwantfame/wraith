// Host stand-in: a "task" is kept for the suite to run. vTaskDelay() moves the
// clock and runs whatever the suite scheduled; it ends the task by throwing.
#pragma once

#include <functional>

#include "Arduino.h"

struct FakeTaskEnd {};
inline std::function<void()> g_taskBody;
inline std::function<void()> g_onTaskDelay;  // called after each delay
inline uint32_t g_taskEndsAtMs = 0;

inline int xTaskCreate(void (*fn)(void*), const char*, uint32_t, void* arg, UBaseType_t,
                       void* handle) {
  g_taskBody = [fn, arg] { fn(arg); };
  if (handle != nullptr) *static_cast<TaskHandle_t*>(handle) = &g_taskBody;
  return pdPASS;
}
inline void vTaskDelete(TaskHandle_t) {}
inline void xTaskNotifyGive(TaskHandle_t) {}
// Only reached with nothing left to do, so the task ends here for now.
inline uint32_t ulTaskNotifyTake(int, uint32_t) { throw FakeTaskEnd{}; }
inline void vTaskDelay(uint32_t ms) {
  g_nowMs += ms;
  if (g_onTaskDelay) g_onTaskDelay();
  if (static_cast<int32_t>(g_nowMs - g_taskEndsAtMs) >= 0) throw FakeTaskEnd{};
}
inline unsigned uxTaskGetStackHighWaterMark(void*) { return 1000; }
