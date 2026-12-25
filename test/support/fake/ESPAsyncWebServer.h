// Host stand-in for ESPAsyncWebServer: routes are registered as in the firmware
// and a suite dispatches requests to them. Matching follows the library: handlers
// in registration order, a plain path also matches everything below it, a filter
// can make a handler step aside, and onNotFound gets the rest.
#pragma once

#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Arduino.h"

enum WebRequestMethod { HTTP_GET = 1, HTTP_POST = 2, HTTP_PUT = 4 };

struct AsyncClient {
  using Data = std::function<void(void*, AsyncClient*, void*, size_t)>;
  IPAddress local{192, 168, 1, 50};
  bool closed = false;
  Data data;
  IPAddress localIP() const { return local; }
  void close() { closed = true; }
  void onData(Data fn, void*) { data = std::move(fn); }
};

struct AsyncWebParameter {
  String text;
  const String& value() const { return text; }
};

struct AsyncWebServerResponse {
  static inline int live = 0;
  int code;
  std::string body;
  std::vector<std::pair<std::string, std::string>> headers;
  AsyncWebServerResponse(int status, std::string text) : code(status), body(std::move(text)) {
    ++live;
  }
  AsyncWebServerResponse(const AsyncWebServerResponse&) = delete;
  AsyncWebServerResponse& operator=(const AsyncWebServerResponse&) = delete;
  ~AsyncWebServerResponse() { --live; }
  void addHeader(const char* name, const char* value) { headers.emplace_back(name, value); }
};

class AsyncWebServerRequest {
 public:
  // --- what the client sent (set by the suite) ---
  WebRequestMethod verb = HTTP_GET;
  String path, hostName;
  std::map<std::string, String> headers;  // lower-case names
  std::map<std::string, AsyncWebParameter> params;
  std::string payload;
  AsyncClient connection;
  // --- what came back ---
  int code = 0;
  std::string answer, location;
  bool aborted = false;

  void* _tempObject = nullptr;
  std::function<void()> disconnected;

  AsyncWebServerRequest() = default;
  AsyncWebServerRequest(const AsyncWebServerRequest&) = delete;
  AsyncWebServerRequest& operator=(const AsyncWebServerRequest&) = delete;
  ~AsyncWebServerRequest() { std::free(_tempObject); }

  int method() const { return verb; }
  const String& url() const { return path; }
  const String& host() const { return hostName; }
  AsyncClient* client() { return &connection; }
  bool hasHeader(const char* name) const { return headers.count(lower(name)) > 0; }
  String header(const char* name) const {
    return hasHeader(name) ? headers.at(lower(name)) : String();
  }
  bool hasParam(const char* name) const { return params.count(name) > 0; }
  const AsyncWebParameter* getParam(const char* name) const { return &params.at(name); }
  void onDisconnect(std::function<void()> fn) { disconnected = std::move(fn); }

  void send(int status, const char* = "", const char* content = "") {
    if (aborted) return;
    code = status;
    answer = content;
  }
  void send(AsyncWebServerResponse* r) {
    send(r->code, "", r->body.c_str());
    delete r;
  }
  AsyncWebServerResponse* beginResponse(int status, const char*, const uint8_t* data, size_t n) {
    return new AsyncWebServerResponse(status, std::string(data, data + n));
  }
  void redirect(const char* to) {
    code = 302;
    location = to;
  }
  void abort() {
    aborted = true;
    code = 0;
    answer.clear();
  }

 private:
  static std::string lower(const char* name) {
    String s(name);
    s.toLowerCase();
    return s;
  }
};

using ArRequestHandlerFunction = std::function<void(AsyncWebServerRequest*)>;
using ArRequestFilterFunction = std::function<bool(AsyncWebServerRequest*)>;
using ArUploadHandlerFunction = std::function<void(AsyncWebServerRequest*, const String&, size_t,
                                                   uint8_t*, size_t, bool)>;

class AsyncWebHandler {
 public:
  virtual ~AsyncWebHandler() = default;
  AsyncWebHandler& setFilter(ArRequestFilterFunction fn) {
    filter_ = std::move(fn);
    return *this;
  }
  bool accepts(AsyncWebServerRequest* req) const {
    return (!filter_ || filter_(req)) && canHandle(req);
  }
  virtual bool canHandle(AsyncWebServerRequest*) const { return false; }
  virtual std::string apiPath() const { return ""; }  // for apiPaths() below
  virtual void handleRequest(AsyncWebServerRequest*) {}

 protected:
  static bool pathMatches(const std::string& uri, const String& url) {
    return url == uri || url.rfind(uri + "/", 0) == 0;
  }

 private:
  ArRequestFilterFunction filter_;
};

struct AsyncCallbackWebHandler : AsyncWebHandler {
  std::string uri;
  int method = 0;
  ArRequestHandlerFunction run;
  ArUploadHandlerFunction upload;
  bool canHandle(AsyncWebServerRequest* req) const override {
    return req->method() == method && pathMatches(uri, req->url());
  }
  void handleRequest(AsyncWebServerRequest* req) override { run(req); }
  std::string apiPath() const override { return uri.rfind("/api/", 0) == 0 ? uri : ""; }
};

struct DefaultHeaders {
  std::map<std::string, std::string> set;
  static DefaultHeaders& Instance() {
    static DefaultHeaders instance;
    return instance;
  }
  void addHeader(const char* name, const char* value) { set[name] = value; }
};

enum AwsEventType { WS_EVT_CONNECT, WS_EVT_DISCONNECT, WS_EVT_DATA };

using AsyncWebSocketSharedBuffer = std::shared_ptr<std::vector<uint8_t>>;

struct AsyncWebSocketClient {
  AsyncClient connection;
  std::string lastText;
  bool closed = false;
  bool stalled = false;  // its queue is full
  uint32_t number = 0;
  int pushes = 0;
  uint32_t id() const { return number; }
  AsyncClient* client() { return &connection; }
  void close() { closed = true; }
  void setCloseClientOnQueueFull(bool) {}
  void text(const char* data, size_t len) { lastText.assign(data, len); }
};

class AsyncWebSocket : public AsyncWebHandler {
 public:
  using Event = std::function<void(AsyncWebSocket*, AsyncWebSocketClient*, AwsEventType, void*,
                                   uint8_t*, size_t)>;
  explicit AsyncWebSocket(const char*) {}
  bool canHandle(AsyncWebServerRequest* req) const override { return req->url() == "/ws"; }
  void onEvent(Event fn) { event = std::move(fn); }
  size_t count() const { return live_.size(); }
  // No textAll(): the library's reads freed memory when it drops a client.
  bool text(uint32_t id, const AsyncWebSocketSharedBuffer& data) {
    for (const auto& c : live_) {
      if (c->number != id) continue;
      if (c->stalled) {
        disconnect(*c);
        return false;
      }
      c->lastText.assign(data->begin(), data->end());
      ++c->pushes;
      return true;
    }
    return false;
  }
  // For the suite: a browser connects, or its connection ends.
  AsyncWebSocketClient& connect() {
    live_.push_back(std::make_unique<AsyncWebSocketClient>());
    AsyncWebSocketClient& c = *live_.back();
    c.number = ++lastId_;
    event(this, &c, WS_EVT_CONNECT, nullptr, nullptr, 0);
    return c;
  }
  void disconnect(AsyncWebSocketClient& c) {
    event(this, &c, WS_EVT_DISCONNECT, nullptr, nullptr, 0);
    for (auto it = live_.begin(); it != live_.end(); ++it) {
      if (it->get() != &c) continue;
      live_.erase(it);
      return;
    }
  }
  Event event;

 private:
  std::vector<std::unique_ptr<AsyncWebSocketClient>> live_;
  uint32_t lastId_ = 0;
};

class AsyncWebServer {
 public:
  explicit AsyncWebServer(int) { instance = this; }
  ~AsyncWebServer() { instance = nullptr; }
  inline static AsyncWebServer* instance = nullptr;

  AsyncWebHandler& on(const char* uri, int method, ArRequestHandlerFunction run,
                      ArUploadHandlerFunction upload = nullptr) {
    auto h = std::make_unique<AsyncCallbackWebHandler>();
    h->uri = uri;
    h->method = method;
    h->run = std::move(run);
    h->upload = std::move(upload);
    owned_.push_back(std::move(h));
    handlers_.push_back(owned_.back().get());
    return *owned_.back();
  }
  // Takes ownership, except of the web socket (a member of the caller).
  void addHandler(AsyncWebHandler* h) {
    if (auto* socket = dynamic_cast<AsyncWebSocket*>(h)) {
      ws = socket;
      return;
    }
    owned_.emplace_back(h);
    handlers_.push_back(h);
  }
  void onNotFound(ArRequestHandlerFunction fn) { notFound_ = std::move(fn); }
  void begin() {}

  std::vector<std::string> apiPaths() const {
    std::vector<std::string> out;
    for (AsyncWebHandler* h : handlers_) {
      if (!h->apiPath().empty()) out.push_back(h->apiPath());
    }
    return out;
  }
  AsyncWebHandler* find(AsyncWebServerRequest& req) const {
    for (AsyncWebHandler* h : handlers_) {
      if (h->accepts(&req)) return h;
    }
    return nullptr;
  }
  void dispatch(AsyncWebServerRequest& req) {
    if (AsyncWebHandler* h = find(req)) {
      h->handleRequest(&req);
    } else {
      notFound_(&req);
    }
  }
  AsyncWebSocket* ws = nullptr;

 private:
  std::vector<std::unique_ptr<AsyncWebHandler>> owned_;
  std::vector<AsyncWebHandler*> handlers_;
  ArRequestHandlerFunction notFound_;
};
