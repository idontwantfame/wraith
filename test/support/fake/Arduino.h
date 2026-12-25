// Host stand-in for the parts of the Arduino core the tested sources use. Time
// only moves when a suite advances g_nowMs.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <string>
#include <utility>

#include "WString.h"
#include "freertos/FreeRTOS.h"

inline uint32_t g_nowMs = 1000;
// Runs once inside the next millis() call: lets a suite act as another task that
// preempts the code under test at that point.
inline std::function<void()> g_onNextMillis;

inline uint32_t millis() {
  if (g_onNextMillis) {
    const auto act = std::move(g_onNextMillis);
    g_onNextMillis = nullptr;
    act();
  }
  return g_nowMs;
}

inline bool g_logToStdout = false;
#define WRAITH_FAKE_LOG(level, ...)                              \
  do {                                                           \
    if (g_logToStdout) {                                         \
      std::printf("    [%9.2fs] " level " ", g_nowMs / 1000.0);  \
      std::printf(__VA_ARGS__);                                  \
      std::printf("\n");                                         \
    }                                                            \
  } while (0)
#define log_i(...) WRAITH_FAKE_LOG("I", __VA_ARGS__)
#define log_w(...) WRAITH_FAKE_LOG("W", __VA_ARGS__)
#define log_e(...) WRAITH_FAKE_LOG("E", __VA_ARGS__)

struct FakeRestart {};

// Heap figures a suite can lower to act out a controller that is short of memory.
struct FakeEsp {
  uint32_t largestBlock = 100000;
  uint32_t getFreeHeap() const { return 120000; }
  uint32_t getMinFreeHeap() const { return 90000; }
  uint32_t getMaxAllocHeap() const { return largestBlock; }
  uint64_t getEfuseMac() const { return 0x563412000000ull; }  // "wraith-123456"
  [[noreturn]] void restart() { throw FakeRestart{}; }        // the suite catches it
};
inline FakeEsp ESP;

// The serial console: a suite types into `in` and reads `out`.
#define F(text) text
struct FakeSerial {
  std::string in, out;
  void begin(unsigned long) {}
  void setTxTimeoutMs(uint32_t) {}
  int available() const { return static_cast<int>(in.size()); }
  int read() {
    const char c = in.front();
    in.erase(0, 1);
    return c;
  }
  void println(const char* text) { out += std::string(text) + "\n"; }
  template <typename... Args>
  void printf(const char* format, Args... args) {
    char line[256];
    std::snprintf(line, sizeof(line), format, args...);
    out += line;
  }
};
inline FakeSerial Serial;

inline void delay(uint32_t ms) { g_nowMs += ms; }
inline void configTzTime(const char* tz, const char*, const char* = nullptr,
                         const char* = nullptr) {
  setenv("TZ", tz, 1);
  tzset();
}
