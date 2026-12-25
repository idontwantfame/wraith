// json_fields.h — checks that a request body has the fields a route needs.
//
// ArduinoJson reads a missing or mistyped field as a default. For a route that
// saves settings, that turns a partial or misspelt request into "erase the rest",
// so every JSON route names its fields and refuses anything else.
//
// Pure logic (ArduinoJson only), so it is host-tested (test/test_web_routes).
#pragma once

#include <ArduinoJson.h>

#include <initializer_list>
#include <string>

namespace fogger {

enum class JsonType : uint8_t { kString, kBool, kInteger, kNumber };

struct JsonField {
  const char* name;
  JsonType type;
  bool required = true;  // an optional field may be absent, but not of another type
};

inline bool jsonHasType(JsonVariantConst v, JsonType type) {
  switch (type) {
    case JsonType::kString: return v.is<const char*>();
    case JsonType::kBool: return v.is<bool>();
    case JsonType::kInteger: return v.is<long>();
    case JsonType::kNumber: return v.is<double>();
  }
  return false;
}

inline const char* jsonTypeName(JsonType type) {
  switch (type) {
    case JsonType::kString: return "text";
    case JsonType::kBool: return "true or false";
    case JsonType::kInteger: return "a whole number";
    case JsonType::kNumber: return "a number";
  }
  return "";
}

// "" when `json` is an object with all these fields, else what is wrong with it.
inline std::string jsonFieldError(JsonVariantConst json,
                                  std::initializer_list<JsonField> fields) {
  if (!json.is<JsonObjectConst>()) return "a JSON object is required";
  for (const JsonField& field : fields) {
    const JsonVariantConst v = json[field.name];
    if (v.isNull() && !field.required) continue;
    if (v.isNull()) return std::string("missing field: ") + field.name;
    if (!jsonHasType(v, field.type)) {
      return std::string(field.name) + " must be " + jsonTypeName(field.type);
    }
  }
  return "";
}

}  // namespace fogger
