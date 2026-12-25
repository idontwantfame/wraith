// web_http.cpp — see web_http.h.
#include "web_http.h"

namespace fogger {

void sendDoc(AsyncWebServerRequest* req, const JsonDocument& doc, int code) {
  const std::string body = jsonText(doc);
  req->send(code, "application/json", body.c_str());
}

void sendError(AsyncWebServerRequest* req, int code, const char* error) {
  JsonDocument doc;
  doc["ok"] = false;
  if (error != nullptr) doc["error"] = error;
  sendDoc(req, doc, code);
}

void sendResult(AsyncWebServerRequest* req, bool ok, const char* error) {
  if (!ok) {
    sendError(req, 400, error);
    return;
  }
  JsonDocument doc;
  doc["ok"] = true;
  sendDoc(req, doc);
}

void replyOutOfMemory(AsyncWebServerRequest* req) {
  log_w("web: out of memory in %s (largest block %u)", req->url().c_str(),
        (unsigned)ESP.getMaxAllocHeap());
  if (ESP.getMaxAllocHeap() >= kMinReplyBlock) {
    try {
      req->send(503, "application/json", "{\"ok\":false,\"error\":\"out of memory, try again\"}");
      return;
    } catch (const std::bad_alloc&) {
      log_w("web: no room for that answer either; dropping the connection");
    }
  }
  req->abort();
}

AsyncCallbackJsonWebHandler* makeJsonPost(const char* uri, ArJsonRequestHandlerFunction handler,
                                          int maxBodyBytes) {
  auto* h = new AsyncCallbackJsonWebHandler(uri, std::move(handler));
  h->setMethod(HTTP_POST);
  h->setMaxContentLength(maxBodyBytes);
  h->setFilter([](AsyncWebServerRequest* req) { return !req->hasHeader("Transfer-Encoding"); });
  return h;
}

}  // namespace fogger
