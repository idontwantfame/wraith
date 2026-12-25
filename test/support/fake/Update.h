// Host stand-in for the flash writer: records what happened to the other slot.
#pragma once

#include <cstddef>
#include <cstdint>

#define U_FLASH 0
#define UPDATE_SIZE_UNKNOWN 0xFFFFFFFF

struct FakeUpdate {
  bool running = false;
  int begins = 0;
  size_t written = 0;
  bool bootable = false;  // the new image has been made the one to start
  bool failWrite = false;
  bool begin(size_t, int) {
    ++begins;
    written = 0;
    return running = true;
  }
  size_t write(uint8_t*, size_t len) {
    if (failWrite) return 0;
    written += len;
    return len;
  }
  void abort() { running = false; }
  bool end(bool) {
    running = false;
    return bootable = true;
  }
  bool isFinished() const { return true; }
  const char* errorString() const { return "flash error"; }
};
inline FakeUpdate Update;
