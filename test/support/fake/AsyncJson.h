// Host stand-in for the library's JSON body handler, see ESPAsyncWebServer.h.
#pragma once

#include <ArduinoJson.h>

#include "ESPAsyncWebServer.h"

using ArJsonRequestHandlerFunction = std::function<void(AsyncWebServerRequest*, JsonVariant&)>;

class AsyncCallbackJsonWebHandler : public AsyncWebHandler {
 public:
  AsyncCallbackJsonWebHandler(const char* uri, ArJsonRequestHandlerFunction fn)
      : uri_(uri), run_(std::move(fn)) {}
  void setMethod(int method) { method_ = method; }
  void setMaxContentLength(size_t n) { maxBytes_ = n; }

  bool canHandle(AsyncWebServerRequest* req) const override {
    return (req->method() & method_) != 0 && pathMatches(uri_, req->url()) &&
           (req->method() == HTTP_GET || req->header("Content-Type") == "application/json");
  }
  std::string apiPath() const override { return uri_; }
  void handleRequest(AsyncWebServerRequest* req) override {
    if (req->payload.size() > maxBytes_) {
      req->send(413);
      return;
    }
    JsonDocument doc;
    if (req->method() != HTTP_GET && deserializeJson(doc, req->payload)) {
      req->send(400);
      return;
    }
    JsonVariant json = doc.as<JsonVariant>();
    run_(req, json);
  }

 private:
  std::string uri_;
  ArJsonRequestHandlerFunction run_;
  int method_ = HTTP_GET | HTTP_POST | HTTP_PUT;  // the library's default
  size_t maxBytes_ = 16384;
};
