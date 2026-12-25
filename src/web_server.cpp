// web_server.cpp — life cycle, live status, access rules and the page itself.
// The API routes are in web_routes_*.cpp. See web_server.h.
#include "web_server.h"

#include <esp_system.h>
#include <esp_timer.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

#include "fw_version.h"
#include "setup_access.h"
#include "web_assets.h"  // generated from data/ by tools/web_assets.py

namespace fogger {
namespace {

// The web UI is compiled into the firmware, gzipped (tools/web_assets.py), so it
// is covered by the image signature and always matches the firmware.
void sendAsset(AsyncWebServerRequest* req, const web::Asset& asset) {
  std::unique_ptr<AsyncWebServerResponse> res(
      req->beginResponse(200, asset.contentType, asset.gzip, asset.gzipLen));
  res->addHeader("Content-Encoding", "gzip");
  res->addHeader("Cache-Control", "no-cache");  // revalidate: it changes with each update
  req->send(res.release());
}

const web::Asset& indexAsset() {
  for (size_t i = 0; i < web::kAssetCount; ++i) {
    if (std::strcmp(web::kAssets[i].path, "/index.html") == 0) return web::kAssets[i];
  }
  return web::kAssets[0];  // unreachable: the generator requires index.html
}

// Lowercase host, with any :port stripped.
String bareHost(const String& in) {
  String h = in;
  const int colon = h.indexOf(':');
  if (colon >= 0) h = h.substring(0, colon);
  h.toLowerCase();
  return h;
}

// esp_reset_reason() as words, for /api/status (the numeric code is sent too).
const char* resetReasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "reset pin";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout (power dip)";
    default: return "other";
  }
}

// What may be done while the setup network is up: the allow-list in setup_access.h.
bool allowedOnSetupNetwork(AsyncWebServerRequest* req) {
  const SetupMethod method = req->method() == HTTP_POST  ? SetupMethod::kPost
                             : req->method() == HTTP_GET ? SetupMethod::kGet
                                                         : SetupMethod::kOther;
  return setupNetworkAllows(method, req->url().c_str());
}

// WebSocket status cadence: at most one push a second (status frames arrive
// 4-10 times a second; pushing each one churned the heap until an allocation
// failed and rebooted the controller), and at least one (a heartbeat keeps the
// UI clock ticking when no frames arrive).
constexpr uint32_t kStatusPushMs = 1000;

}  // namespace

bool setupNetworkUp() { return (WiFi.getMode() & WIFI_MODE_AP) != 0; }

bool originMatchesHost(AsyncWebServerRequest* req) {
  if (!req->hasHeader("Origin")) return true;
  String origin = req->header("Origin");
  String host = req->host();
  origin.toLowerCase();
  host.toLowerCase();
  return origin == "http://" + host;
}

// --- Life cycle -----------------------------------------------------------------

bool WebServer::begin(const WebServerDeps& deps) {
  deps_ = deps;
  if (deps_.fogger == nullptr || deps_.wifi == nullptr || deps_.config == nullptr ||
      deps_.ota == nullptr) {
    log_e("web: missing dependencies");
    return false;
  }

  ws_.onEvent([this](AsyncWebSocket*, AsyncWebSocketClient* client, AwsEventType type, void*,
                     uint8_t*, size_t) { handleWsEvent(client, type); });
  // Reject a cross-site WebSocket upgrade (same host/origin rules as the REST
  // guard) so a foreign page can't hijack the live telemetry stream.
  ws_.setFilter([this](AsyncWebServerRequest* req) {
    if (!hostAllowed(req->host())) return false;
    if (!originMatchesHost(req)) return false;
    return true;
  });
  server_.addHandler(&ws_);

  // Security headers on every response (X-Frame-Options stops clickjacking of
  // the two-tap START, which a <meta> CSP cannot).
  DefaultHeaders::Instance().addHeader("X-Frame-Options", "DENY");
  DefaultHeaders::Instance().addHeader("X-Content-Type-Options", "nosniff");
  DefaultHeaders::Instance().addHeader("Referrer-Policy", "no-referrer");

  registerFogRoutes();
  registerMachineRoutes();
  registerSettingsRoutes();
  registerSystemRoutes();
  registerOtaRoute();
  registerPageRoutes();
  server_.begin();
  log_i("web: HTTP server started on :80");
  return true;
}

// The library's cleanupClients() isn't needed: handleWsEvent() limits the clients,
// and each is removed when its connection ends.
void WebServer::loop() {
  // Pushes ride on BLE status frames; with the machine off / out of range none
  // arrive, so the UI clock, link state and program countdown would freeze.
  // Send a heartbeat push whenever none has gone out for a while.
  if (millis() - lastPushMs_ >= kStatusPushMs) broadcastStatus();
}

// --- Routes ---------------------------------------------------------------------

void WebServer::onGet(const char* uri, Handler handler) {
  server_.on(uri, HTTP_GET, [this, handler = std::move(handler)](AsyncWebServerRequest* req) {
    runRoute(req, [&] {
      if (guardRequest(req)) handler(req);
    });
  });
}

void WebServer::onPost(const char* uri, Handler handler) {
  server_.on(uri, HTTP_POST, [this, handler = std::move(handler)](AsyncWebServerRequest* req) {
    runRoute(req, [&] {
      if (guardRequest(req)) handler(req);
    });
  });
}

void WebServer::onJson(const char* uri, JsonHandler handler, int maxBodyBytes) {
  server_.addHandler(makeJsonPost(
      uri,
      [this, handler = std::move(handler)](AsyncWebServerRequest* req, JsonVariant& json) {
        runRoute(req, [&] {
          if (guardRequest(req)) handler(req, json);
        });
      },
      maxBodyBytes));
}

// The web UI (built into the firmware) and the captive portal.
void WebServer::registerPageRoutes() {
  // Foreign-Host requests on the softAP skip these routes and fall through to
  // onNotFound, which redirects them to our own address.
  const auto notPortalRedirect = [this](AsyncWebServerRequest* req) {
    return !needsPortalRedirect(req);
  };
  for (size_t i = 0; i < web::kAssetCount; ++i) {
    const web::Asset* asset = &web::kAssets[i];
    server_.on(asset->path, HTTP_GET, [asset](AsyncWebServerRequest* req) {
      runRoute(req, [&] { sendAsset(req, *asset); });
    }).setFilter(notPortalRedirect);
  }
  server_.on("/", HTTP_GET, [](AsyncWebServerRequest* req) {
    runRoute(req, [&] { sendAsset(req, indexAsset()); });
  }).setFilter(notPortalRedirect);
  server_.onNotFound([this](AsyncWebServerRequest* req) {
    runRoute(req, [&] {
      // Unknown API paths are real 404s, not the SPA (don't mask typos/errors).
      if (req->url().startsWith("/api/")) {
        sendError(req, 404, "not found");
        return;
      }
      // Captive probes (/generate_204, /hotspot-detect.html, /ncsi.txt, …) and any
      // other foreign-Host request on the softAP: redirect to our own address. The
      // non-"success" answer makes the OS open its sign-in sheet on our UI.
      if (needsPortalRedirect(req)) {
        req->redirect(("http://" + WiFi.softAPIP().toString() + "/").c_str());
        return;
      }
      // Serve the UI (HTTP 200) for any other unknown path: the SPA client-routing
      // fallback.
      sendAsset(req, indexAsset());
    });
  });
}

// --- Live status ------------------------------------------------------------------

void WebServer::addMachineStatus(JsonDocument& doc) const {
  const FoggerSnapshot snap = deps_.fogger->snapshot();
  const StatusFrame& f = snap.status;
  char fault[8];
  snprintf(fault, sizeof(fault), "0x%04x", f.faultMirror);

  JsonObject ble = doc["ble"].to<JsonObject>();
  ble["link"] = linkStateName(snap.link);
  ble["connected"] = snap.connected;
  ble["rssi"] = snap.rssi;
  ble["valid"] = f.valid;
  ble["fogging"] = f.isFogging();
  // Whole seconds until the run limit stops this run, rounded up; 0 = nothing to
  // count down (no run, or the limit is reached and its STOP not sent yet).
  ble["run_left_s"] = (snap.runRemainingMs + 999) / 1000;
  // A STOP waits for the link: it goes out when the machine reconnects.
  ble["stop_pending"] = deps_.fogger->stopPending();
  ble["density"] = f.density;
  ble["fan"] = f.fan;
  ble["batt_a"] = f.batteryA;
  ble["batt_b"] = f.batteryB;
  ble["batt_min"] = f.batteryMin();
  ble["charger"] = f.chargerPresent != 0;
  ble["charge_done"] = f.chargeComplete != 0;
  ble["fault"] = fault;
  ble["frames"] = snap.framesParsed;
  ble["target"] = deps_.fogger->targetMac();

  if (deps_.seq == nullptr) return;
  const SeqStatus ss = deps_.seq->status();
  JsonObject prog = doc["program"].to<JsonObject>();
  prog["running"] = ss.running;
  prog["phase"] = seqPhaseName(ss.phase);
  prog["cycle"] = ss.cycle;
  prog["repeats"] = ss.repeats;
  prog["phase_remaining_ms"] = ss.phaseRemainingMs;
  prog["last_stop"] = ss.lastStop;
}

void WebServer::addNetworkStatus(JsonDocument& doc) const {
  const WifiStatus w = deps_.wifi->status();
  JsonObject wifi = doc["wifi"].to<JsonObject>();
  wifi["mode"] = wifiModeName(w.mode);
  // The saved home network's name is not shown while the open setup network is
  // up (this JSON is also pushed to clients on it).
  wifi["ssid"] = setupNetworkUp() ? std::string() : w.ssid;
  wifi["ip"] = w.ip;
  wifi["rssi"] = w.rssi;
  wifi["bssid"] = w.bssid;
  wifi["channel"] = w.channel;
  wifi["portal"] = w.portal;
  // Lets the UI tell it is being used over the open setup network (setup only).
  if (setupNetworkUp()) wifi["ap_ip"] = WiFi.softAPIP().toString().c_str();
  wifi["host"] = deps_.wifi->hostname();

  const bool mqttEnabled = deps_.config->mqttEnabled();
  doc["mqtt_enabled"] = mqttEnabled;
  JsonObject mq = doc["mqtt"].to<JsonObject>();
  mq["enabled"] = mqttEnabled;
  mq["connected"] = deps_.mqtt != nullptr && deps_.mqtt->connected();
  mq["error"] = deps_.mqtt != nullptr ? deps_.mqtt->lastError() : std::string();
}

void WebServer::addDeviceStatus(JsonDocument& doc) const {
  doc["fw_build"] = fwBuild();
  // False for about a minute after an update: a restart now returns to the
  // previous firmware (boot_trial.h).
  doc["fw_confirmed"] = !deps_.ota->onTrial();
  // Why and when the controller last started, and how many pages hold a live
  // WebSocket: an unexplained reboot, or stale clients eating the heap, show here.
  JsonObject boot = doc["boot"].to<JsonObject>();
  const esp_reset_reason_t reason = esp_reset_reason();
  boot["reason"] = resetReasonName(reason);
  boot["reason_code"] = static_cast<int>(reason);
  boot["uptime_s"] = static_cast<uint32_t>(esp_timer_get_time() / 1000000);
  doc["ws_clients"] = ws_.count();

  JsonObject tm = doc["time"].to<JsonObject>();
  tm["synced"] = deps_.time != nullptr && deps_.time->synced();
  if (deps_.time != nullptr) {
    tm["local"] = deps_.time->localString();
    tm["utc"] = deps_.time->isoUtc();
    tm["tz"] = deps_.config->timezone();
    // While nobody has chosen one, the page sets the phone's own time zone.
    tm["tz_chosen"] = deps_.config->timezoneChosen();
  }

  // Heap headroom: a failed allocation here once rebooted the controller.
  JsonObject heap = doc["heap"].to<JsonObject>();
  heap["free"] = ESP.getFreeHeap();
  heap["min_free"] = ESP.getMinFreeHeap();    // lowest since boot
  heap["max_block"] = ESP.getMaxAllocHeap();  // largest single allocation possible
}

std::string WebServer::buildStatusJson() const {
  JsonDocument doc;
  addMachineStatus(doc);
  addNetworkStatus(doc);
  addDeviceStatus(doc);
  return jsonText(doc);
}

void WebServer::handleWsEvent(AsyncWebSocketClient* client, AwsEventType type) {
  if (type == WS_EVT_DISCONNECT) {
    for (auto& slot : wsClients_) {
      uint32_t id = client->id();
      if (slot.compare_exchange_strong(id, 0)) return;
    }
    return;
  }
  if (type != WS_EVT_CONNECT) return;
  // The page only listens: the one thing it sends is its goodbye. So whatever arrives
  // ends the connection here, unread. The library's parser writes past the packet when
  // a frame header arrives split, and reads freed memory when data follows a goodbye.
  client->client()->onData([](void*, AsyncClient* c, void*, size_t) { c->close(); }, nullptr);
  const bool hasSlot = std::any_of(wsClients_.begin(), wsClients_.end(), [&](auto& slot) {
    uint32_t free = 0;
    return slot.compare_exchange_strong(free, client->id());
  });
  // Firmware is built with exceptions: an uncaught bad_alloc anywhere aborts
  // the chip, and a reset mid-fog leaves the machine spraying for a minute.
  try {
    if (!hasSlot) {
      client->close();
      return;
    }
    // A client that stops reading (a dead page, a phone that changed networks)
    // is dropped once WS_MAX_QUEUED_MESSAGES pile up, instead of holding them
    // (and that heap) until TCP gives up. A live page simply reconnects.
    client->setCloseClientOnQueueFull(true);
    const std::string json = buildStatusJson();
    client->text(json.data(), json.size());  // prime the new client
  } catch (const std::bad_alloc&) {
    log_w("web: out of memory priming a WebSocket client; dropping it");
    client->client()->close();  // raw TCP close: a WS close frame allocates
  }
}

void WebServer::pushStatus(const FoggerSnapshot&) {
  if (millis() - lastPushMs_ < kStatusPushMs) return;  // see kStatusPushMs
  broadcastStatus();
}

void WebServer::broadcastStatus() {
  lastPushMs_ = millis();  // frame pushes and heartbeats share one cadence
  if (ws_.count() == 0) return;
  // No "all clients ready" gate: one stale client would freeze every page, and
  // it would never fill up enough to be closed (see setCloseClientOnQueueFull).
  // Low on memory: skip this update rather than push the heap to the edge.
  if (ESP.getMaxAllocHeap() < kMinReplyBlock) {
    log_w("web: low memory (largest block %u); status push skipped",
          (unsigned)ESP.getMaxAllocHeap());
    return;
  }
  try {
    const std::string json = buildStatusJson();
    const auto message = std::make_shared<std::vector<uint8_t>>(json.begin(), json.end());
    // One by one, not textAll(): dropping a client that stopped reading removes it
    // from the list textAll() is walking, which then goes on from freed memory.
    for (const auto& slot : wsClients_) {
      const uint32_t id = slot.load();
      if (id != 0) ws_.text(id, message);
    }
  } catch (const std::bad_alloc&) {
    // Runs on the loop task: skip one UI update rather than reboot (no STOP).
    log_w("web: out of memory; status push skipped");
  }
}

// --- Access rules -------------------------------------------------------------------

bool WebServer::hostAllowed(const String& hostIn) const {
  // Also called from the library's filters, outside any route: out of memory
  // means no.
  try {
    const String host = bareHost(hostIn);
    if (host.length() == 0 || host == "0.0.0.0") return false;  // never an unset iface
    const std::string hn = deps_.wifi->hostname();
    if (!hn.empty()) {
      String mdns = String(hn.c_str()) + ".local";
      mdns.toLowerCase();
      if (host == mdns) return true;
    }
    const String ap = WiFi.softAPIP().toString();
    const String sta = WiFi.localIP().toString();
    if (ap != "0.0.0.0" && host == ap) return true;
    return sta != "0.0.0.0" && host == sta;
  } catch (const std::bad_alloc&) {
    return false;
  }
}

bool WebServer::requestOnAp(AsyncWebServerRequest* req) const {
  // True only if this request physically arrived on the softAP interface. Tied
  // to the connection, not to mode_, so it can't be stale (e.g. while mode_ is
  // still kApPortal but STA has silently reconnected to the LAN).
  if (req->client() == nullptr) return false;
  return IPAddress(req->client()->localIP()) == WiFi.softAPIP() &&
         WiFi.softAPIP() != IPAddress(0, 0, 0, 0);
}

bool WebServer::needsPortalRedirect(AsyncWebServerRequest* req) const {
  // The setup AP's wildcard DNS resolves EVERY name to us, so a page already open
  // on the phone could rebind its own origin onto the device. Instead of letting
  // foreign Hosts through on the AP, bounce them (OS captive probes included) to
  // our own address: the UI then runs with a Host we trust, and no API route
  // ever accepts a foreign Host. A redirect still makes iOS/Android/Windows flag
  // the captive network and open the sign-in sheet.
  return requestOnAp(req) && !hostAllowed(req->host());
}

bool WebServer::guardRequest(AsyncWebServerRequest* req) {
  // Every request must carry one of our Hosts (IP / <hostname>.local), on the
  // LAN and on the softAP alike, which defeats DNS rebinding. Captive-portal
  // probes with foreign Hosts are redirected before they reach the UI.
  if (!hostAllowed(req->host())) {
    sendError(req, 403, "bad host");
    return false;
  }
  // A custom header can't be set by a cross-site <form> or simple fetch, so it
  // forces a CORS preflight that this server never answers.
  if (!req->hasHeader("X-Requested-With")) {
    sendError(req, 403, "missing X-Requested-With");
    return false;
  }
  // If an Origin is present it must be same-origin with the request's own Host.
  if (!originMatchesHost(req)) {
    sendError(req, 403, "bad origin");
    return false;
  }
  // The setup network is open, so anyone nearby can join it while it is up.
  // Meanwhile only the status read, the Wi-Fi scan, choosing a network and STOP
  // are allowed (setup_access.h); everything else that acts on the machine or
  // changes the device needs Wraith on the home network.
  if (setupNetworkUp() && !allowedOnSetupNetwork(req)) {
    sendError(req, 403, "setup mode: connect Wraith to your Wi-Fi first");
    return false;
  }
  return true;
}

}  // namespace fogger
