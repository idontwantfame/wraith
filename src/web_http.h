// web_http.h — building blocks shared by the HTTP route files (web_routes_*.cpp).
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <AsyncJson.h>
#include <ESPAsyncWebServer.h>

#include <new>
#include <string>

#include "json_out.h"

namespace fogger {

// Largest JSON body a route needs; the MQTT form gets more for a pasted CA
// certificate (up to 3000 chars, JSON-escaped).
constexpr int kMaxJsonBodyBytes = 2048;
constexpr int kMaxMqttBodyBytes = 6144;

// Don't start building a reply or a status push when the largest free heap block
// is below this: the JSON (~1 KB) plus its per-send copy and the TCP buffers need
// room to spare. (Running out inside the web library costs the connection; see
// tools/library_fixes.py.)
constexpr uint32_t kMinReplyBlock = 4096;

// Send `doc`. Throws std::bad_alloc rather than send a partial one (json_out.h);
// runRoute() answers that.
void sendDoc(AsyncWebServerRequest* req, const JsonDocument& doc, int code = 200);

// {"ok":false,"error":...}
void sendError(AsyncWebServerRequest* req, int code, const char* error);
// {"ok":true}, or a 400 with the error.
void sendResult(AsyncWebServerRequest* req, bool ok, const char* error = nullptr);

// Out of memory in a route: answer 503 if there is room for it, else drop the
// connection. abort() rather than close(): it also keeps the library from
// building a reply of its own afterwards.
void replyOutOfMemory(AsyncWebServerRequest* req);

// The firmware is built with exceptions: a std::bad_alloc that leaves a route
// aborts the chip, and a reset mid-fog leaves the machine spraying for about a
// minute. Every route, filter and upload step runs inside this.
template <typename Route>
void runRoute(AsyncWebServerRequest* req, Route&& route) {
  try {
    route();
  } catch (const std::bad_alloc&) {
    replyOutOfMemory(req);
  }
}

// A POST route with a JSON body. The library otherwise also answers GET with an
// empty body (running the handler on defaults), buffers the body before the
// handler can refuse it, and copies a chunked body into a buffer sized from
// another header without checking that it fits; so: POST only, size-capped, and
// no Transfer-Encoding (such a request gets a 404).
AsyncCallbackJsonWebHandler* makeJsonPost(const char* uri, ArJsonRequestHandlerFunction handler,
                                          int maxBodyBytes);

}  // namespace fogger
