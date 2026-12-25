// web_client.h — the whole controller except main.cpp, driven through its HTTP
// routes: the real web, BLE, program, settings, update, Wi-Fi and MQTT sources
// over the stand-ins in fake/ and the model machine in machine_sim.h.
#pragma once

#include <ArduinoJson.h>
#include <Preferences.h>
#include <Update.h>
#include <esp_system.h>

#include <string>

#include "check.h"
#include "config.h"
#include "machine_sim.h"
#include "web_server.h"

struct Reply {
  int code = 0;
  bool aborted = false;
  std::string text, location;
  JsonDocument json;
  bool ok() const { return code == 200 && json["ok"] == true; }
  std::string error() const { return json["error"] | ""; }
};

// How a request is sent; the defaults are what our own page does.
struct Ask {
  std::string host = "192.168.1.50";
  std::string origin;
  bool xhr = true;
  bool chunked = false;
  bool overSetupNetwork = false;
  std::string contentType = "application/json";
};

inline void fillRequest(AsyncWebServerRequest& r, WebRequestMethod verb, const std::string& target,
                        const Ask& ask) {
  r.verb = verb;
  const size_t q = target.find('?');
  r.path = String(target.substr(0, q));
  if (q != std::string::npos) {
    const std::string query = target.substr(q + 1);
    const size_t eq = query.find('=');
    r.params[query.substr(0, eq)].text =
        String(eq == std::string::npos ? "" : query.substr(eq + 1));
  }
  r.hostName = String(ask.host);
  if (ask.xhr) r.headers["x-requested-with"] = "wraith";
  if (!ask.origin.empty()) r.headers["origin"] = String(ask.origin);
  if (ask.chunked) r.headers["transfer-encoding"] = "chunked";
  if (verb != HTTP_GET) r.headers["content-type"] = String(ask.contentType);
  if (ask.overSetupNetwork) r.connection.local = IPAddress(192, 168, 4, 1);
}

inline Reply readReply(const AsyncWebServerRequest& r) {
  Reply out;
  out.code = r.code;
  out.aborted = r.aborted;
  out.text = r.answer;
  out.location = r.location;
  deserializeJson(out.json, r.answer);
  return out;
}
inline Reply sendRequest(WebRequestMethod verb, const std::string& target,
                         const std::string& body = "", const Ask& how = {}) {
  AsyncWebServerRequest r;
  fillRequest(r, verb, target, how);
  r.payload = body;
  AsyncWebServer::instance->dispatch(r);
  return readReply(r);
}

struct Device {
  sim::Machine& machine;
  sim::Controller control;
  fogger::Config config;
  fogger::WifiManager wifi;
  fogger::OtaUpdater ota;
  fogger::TimeKeeper time;
  fogger::MqttHa mqtt;
  fogger::WebServer web;

  // On the home network with machine A connected, unless told otherwise.
  explicit Device(bool setupMode = false)
      : machine((g_nvs = FakeNvs{}, Update = FakeUpdate{}, WiFi = FakeWifi{}, ESP = FakeEsp{},
                 g_resetReason = ESP_RST_POWERON, sim::reset())) {
    CHECK(config.begin());
    config.setTargetMac(sim::kMachineA);
    WiFi.inRange = "Home";
    WiFi.password = "password";
    fogger::WifiConfig wc;
    wc.ssid = setupMode ? "" : "Home";
    wc.pass = "password";
    wc.hostname = "wraith-test";
    wifi.begin(wc);
    wifi.loop();
    time.begin(fogger::TimeConfig{});
    ota.setMinBuild(100);
    fogger::WebServerDeps deps;
    deps.fogger = &control.ble;
    deps.wifi = &wifi;
    deps.config = &config;
    deps.ota = &ota;
    deps.time = &time;
    deps.seq = &control.seq;
    deps.mqtt = &mqtt;
    CHECK(web.begin(deps));
    run(2000);
    CHECK(control.ble.connected());
  }

  void run(uint32_t ms) { control.run(ms); }

  Reply ask(WebRequestMethod verb, const std::string& target, const std::string& body = "",
            const Ask& how = {}) {
    return sendRequest(verb, target, body, how);
  }
  Reply get(const std::string& target, const Ask& how = {}) {
    return ask(HTTP_GET, target, "", how);
  }
  Reply post(const std::string& target, const std::string& body = "", const Ask& how = {}) {
    return ask(HTTP_POST, target, body, how);
  }

  void startFog() {
    CHECK(post("/api/fog/arm").ok());
    CHECK(post("/api/fog/start").ok());
    run(1500);
    CHECK(machine.output);
  }
};

// A firmware upload, one piece at a time.
struct Upload {
  AsyncWebServerRequest req;
  AsyncCallbackWebHandler* handler = nullptr;
  size_t sent = 0;

  explicit Upload(const std::string& target, const Ask& how = {}) {
    fillRequest(req, HTTP_POST, target, how);
    handler = dynamic_cast<AsyncCallbackWebHandler*>(AsyncWebServer::instance->find(req));
    CHECK(handler != nullptr && handler->upload != nullptr);
  }
  void piece(std::string bytes, bool last) {
    handler->upload(&req, "firmware.bin", sent, reinterpret_cast<uint8_t*>(bytes.data()),
                    bytes.size(), last);
    sent += bytes.size();
  }
  Reply finish() {
    handler->handleRequest(&req);
    return readReply(req);
  }
  void disconnect() {
    if (req.disconnected) req.disconnected();
  }
};

inline std::string firmwareImage(uint32_t build) {
  std::string image(64, 'x');
  image += "WRAITHFW";
  for (int shift = 0; shift < 32; shift += 8) image += static_cast<char>(build >> shift);
  return image + std::string(64, 'y');
}
