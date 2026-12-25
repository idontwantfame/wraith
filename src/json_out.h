// json_out.h — turn a JSON document into text without losing anything quietly.
//
// ArduinoJson doesn't throw when it runs out of memory, it drops members. A
// partial status or settings reply looks valid (and could be saved back), so this
// treats it like any other failed allocation: std::bad_alloc.
#pragma once

#include <ArduinoJson.h>

#include <new>
#include <string>

namespace fogger {

inline std::string jsonText(const JsonDocument& doc) {
  if (doc.overflowed()) throw std::bad_alloc();
  std::string out;
  out.reserve(measureJson(doc));  // one allocation, not a series of regrowths
  serializeJson(doc, out);
  return out;
}

}  // namespace fogger
