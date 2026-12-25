// Host stand-in for NVS. It outlives the Config object, like flash does, and can
// fail from the n-th write on (a flash error, or the power going away).
#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "WString.h"

struct FakeNvs {
  std::map<std::string, std::string> strings;
  std::map<std::string, uint32_t> numbers;
  int writesLeft = -1;  // -1: no failure
  bool spend() {
    if (writesLeft < 0) return true;
    if (writesLeft == 0) return false;
    --writesLeft;
    return true;
  }
};
inline FakeNvs g_nvs;

class Preferences {
 public:
  bool begin(const char*, bool) { return true; }
  bool isKey(const char* k) const { return g_nvs.strings.count(k) || g_nvs.numbers.count(k); }
  bool remove(const char* k) {
    if (!g_nvs.spend()) return false;
    return g_nvs.strings.erase(k) + g_nvs.numbers.erase(k) > 0;
  }
  bool clear() {
    if (!g_nvs.spend()) return false;
    g_nvs.strings.clear();
    g_nvs.numbers.clear();
    return true;
  }
  // Like the real one: the length written, so 0 for an empty string as well as
  // for a failure.
  size_t putString(const char* k, const char* v) {
    if (!g_nvs.spend()) return 0;
    g_nvs.strings[k] = v;
    return g_nvs.strings[k].size();
  }
  String getString(const char* k) const { return String(g_nvs.strings.at(k)); }
  size_t putBool(const char* k, bool v) { return put(k, v, 1); }
  size_t putUShort(const char* k, uint16_t v) { return put(k, v, 2); }
  size_t putUInt(const char* k, uint32_t v) { return put(k, v, 4); }
  bool getBool(const char* k) const { return g_nvs.numbers.at(k) != 0; }
  uint16_t getUShort(const char* k) const { return static_cast<uint16_t>(g_nvs.numbers.at(k)); }
  uint32_t getUInt(const char* k) const { return g_nvs.numbers.at(k); }

 private:
  size_t put(const char* k, uint32_t v, size_t size) {
    if (!g_nvs.spend()) return 0;
    g_nvs.numbers[k] = v;
    return size;
  }
};
