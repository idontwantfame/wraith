// web_server.h — async HTTP + WebSocket control surface.
//
// Serves the SPA (compiled into the firmware from data/, gzipped), exposes a
// REST API (/api/*), pushes live status
// over a WebSocket (/ws), hosts the captive-portal redirect, and accepts web
// OTA uploads. Command handlers latch thread-safe intents into the BLE layer.
//
// Source files: web_server.cpp (life cycle, status, access rules, the page),
// web_routes_fog.cpp, web_routes_settings.cpp, web_routes_ota.cpp, and the
// helpers they share in web_http.h.
//
// NOTE: this is an UNAUTHENTICATED LAN control surface by design (small trusted
// network). Do not expose it to the internet; see docs/ARCHITECTURE.md, "Security model".
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>

#include <array>
#include <atomic>
#include <functional>

#include "config.h"
#include "fogger_ble.h"
#include "mqtt_ha.h"
#include "ota.h"
#include "sequencer.h"
#include "timekeeper.h"
#include "web_http.h"
#include "wifi_mgr.h"

namespace fogger {

struct WebServerDeps {
  FoggerBle* fogger = nullptr;
  WifiManager* wifi = nullptr;
  Config* config = nullptr;
  OtaUpdater* ota = nullptr;
  TimeKeeper* time = nullptr;
  Sequencer* seq = nullptr;
  MqttHa* mqtt = nullptr;  // optional: connection state shown in the UI
};

class WebServer {
 public:
  bool begin(const WebServerDeps& deps);
  void loop();  // WebSocket housekeeping + 1 s status heartbeat (loop task)

  // Broadcast the latest telemetry to all connected WebSocket clients.
  void pushStatus(const FoggerSnapshot& snap);

  // Set true by /api/reboot, OTA success, or factory reset; main acts on it.
  bool rebootPending() const { return rebootPending_; }

 private:
  using Handler = std::function<void(AsyncWebServerRequest*)>;
  using JsonHandler = std::function<void(AsyncWebServerRequest*, JsonVariant&)>;

  // Register one API route. Each runs inside runRoute() and behind guardRequest(),
  // so a handler only has to do its own job.
  void onGet(const char* uri, Handler handler);
  void onPost(const char* uri, Handler handler);
  void onJson(const char* uri, JsonHandler handler, int maxBodyBytes = kMaxJsonBodyBytes);

  void registerFogRoutes();       // web_routes_fog.cpp
  void registerMachineRoutes();   // web_routes_fog.cpp
  void registerSettingsRoutes();  // web_routes_settings.cpp
  void registerSystemRoutes();    // web_routes_settings.cpp
  void registerOtaRoute();        // web_routes_ota.cpp
  void registerPageRoutes();

  // Fog (web_routes_fog.cpp).
  void handleStart(AsyncWebServerRequest* req);
  void handleStop(AsyncWebServerRequest* req);
  void handleProgramStart(AsyncWebServerRequest* req, JsonVariant& json);
  void handleSelectMachine(AsyncWebServerRequest* req, const std::string& mac, bool abandonStop);
  const char* startRefusal();  // why fog may not start now, or nullptr; uses up the arm

  // Settings (web_routes_settings.cpp).
  void sendConfig(AsyncWebServerRequest* req);
  void handleMqtt(AsyncWebServerRequest* req, JsonVariant& json);
  void handleTime(AsyncWebServerRequest* req, JsonVariant& json);
  void handleHostname(AsyncWebServerRequest* req, JsonVariant& json);
  void sendWifiScan(AsyncWebServerRequest* req);

  // OTA (web_routes_ota.cpp).
  void handleOtaChunk(AsyncWebServerRequest* req, size_t index, uint8_t* data, size_t len,
                      bool final);
  void beginOta(AsyncWebServerRequest* req);
  void finishOta(AsyncWebServerRequest* req);
  void sendOtaResult(AsyncWebServerRequest* req);

  void handleWsEvent(AsyncWebSocketClient* client, AwsEventType type);
  std::string buildStatusJson() const;
  void addMachineStatus(JsonDocument& doc) const;
  void addNetworkStatus(JsonDocument& doc) const;
  void addDeviceStatus(JsonDocument& doc) const;
  void broadcastStatus();      // push status to all WS clients (loop task)
  uint32_t lastPushMs_ = 0;    // last push (frame-driven or heartbeat); loop task

  // Reject off-LAN / cross-origin requests to every API route, reads included
  // (defeats DNS-rebinding and CSRF against this unauthenticated LAN surface).
  // Returns true if the request may proceed; otherwise it has already sent a 403.
  bool guardRequest(AsyncWebServerRequest* req);
  bool hostAllowed(const String& host) const;  // host matches one of ours
  bool requestOnAp(AsyncWebServerRequest* req) const;  // arrived on the softAP iface
  // A foreign-Host request on the softAP (captive probe / rebinding attempt):
  // redirect it to our own address instead of serving it.
  bool needsPortalRedirect(AsyncWebServerRequest* req) const;

  AsyncWebServer server_{80};
  AsyncWebSocket ws_{"/ws"};
  static constexpr size_t kMaxWsClients = 4;
  // Ids of the live /ws clients, 0 = free (the library's ids start at 1).
  std::array<std::atomic<uint32_t>, kMaxWsClients> wsClients_{};
  WebServerDeps deps_;
  std::atomic<bool> rebootPending_{false};
  // Server-side fog-start arm: single-use, valid for kArmWindowMs after arming.
  // Stored as a flag + a 64-bit microsecond start time (esp_timer, which never
  // wraps), so an expired arm can never come back into validity. Async-task only.
  // A STOP clears it: whatever was armed before the STOP must not start after it.
  bool armed_ = false;
  int64_t armStartUs_ = 0;
  bool consumeArm();  // true if armed within the window; always disarms
  // Fog on or expected on, a program running, or a STOP still owed to a machine
  // whose link dropped mid-fog (no scans / OTA then: an OTA reboot would discard it).
  bool fogBusy() const;
  AsyncWebServerRequest* otaReq_ = nullptr;  // the one request that owns the OTA session
  uint32_t otaStartMs_ = 0;    // when the owning OTA upload began (stall timeout)
};

// True while Wraith's open setup network is up. The setup-only rule then holds
// for every request, whichever interface it came in on: the home network isn't
// connected meanwhile (the AP is torn down as soon as it is), and it can't be
// fooled by a client addressing the station IP through the AP, or by IPv6.
bool setupNetworkUp();

// Same-origin check: if an Origin is present it must be exactly
// "http://<our Host>" (scheme and port included; the device only serves HTTP).
bool originMatchesHost(AsyncWebServerRequest* req);

}  // namespace fogger
