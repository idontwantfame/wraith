// web_routes_settings.cpp — Wi-Fi, saved settings, MQTT, time, name, restart.
// See web_server.h.
#include <mbedtls/x509_crt.h>

#include "json_fields.h"
#include "web_server.h"

namespace fogger {
namespace {

constexpr size_t kMaxTimezone = 63;
constexpr size_t kMaxNtpServer = 253;

// A PEM CA certificate that mbedTLS actually parses (the shape check alone would
// let a garbled paste through, only to fail every TLS handshake later).
bool caPemParses(const std::string& pem) {
  if (!looksLikeCaPem(pem)) return false;
  mbedtls_x509_crt crt;
  mbedtls_x509_crt_init(&crt);
  const int rc = mbedtls_x509_crt_parse(
      &crt, reinterpret_cast<const unsigned char*>(pem.c_str()), pem.size() + 1);
  mbedtls_x509_crt_free(&crt);
  return rc == 0;
}

// Every field of the MQTT form. The page always sends them all: with one missing,
// saving would silently erase or reset that setting.
std::string mqttFieldError(const JsonVariant& json) {
  return jsonFieldError(json, {{"enabled", JsonType::kBool},
                               {"host", JsonType::kString},
                               {"port", JsonType::kInteger},
                               {"transport", JsonType::kString},
                               {"path", JsonType::kString},
                               {"user", JsonType::kString},
                               {"pass", JsonType::kString},
                               {"base_topic", JsonType::kString},
                               {"allow_remote_ignition", JsonType::kBool},
                               {"skip_hostname_check", JsonType::kBool},
                               {"clear_password", JsonType::kBool, false},
                               {"ca_pem", JsonType::kString, false},
                               {"clear_ca", JsonType::kBool, false},
                               {"device_password", JsonType::kString, false}});
}

// Parses + validates the /api/mqtt form into `s` (password and CA are resolved
// by the caller). Returns nullptr on success, else the error to report.
const char* parseMqttForm(JsonVariant& json, MqttSettings& s, std::string& caIn) {
  s.enabled = json["enabled"] | false;
  s.host = json["host"] | "";
  const long port = json["port"] | 1883;
  if (port < 1 || port > 65535) return "invalid port";
  s.port = static_cast<uint16_t>(port);
  s.transport = json["transport"] | "mqtt";
  s.path = json["path"] | "/mqtt";
  s.user = json["user"] | "";
  s.baseTopic = json["base_topic"] | "wraith";
  s.skipHostnameCheck = json["skip_hostname_check"] | false;
  s.allowRemoteIgnition = json["allow_remote_ignition"] | false;
  caIn = json["ca_pem"] | "";
  if (s.host.size() > 253 || s.user.size() > 128 ||
      std::string(json["pass"] | "").size() > 128) {
    return "value too long";
  }
  if (!isValidMqttTransport(s.transport)) return "invalid transport";
  if (!mqttTransportSupported(s.transport)) {
    return "TLS isn't available in this firmware build (not enough RAM on this board)";
  }
  if (!isValidMqttBaseTopic(s.baseTopic)) return "invalid base_topic";
  if (!mqttTransportIsWebSocket(s.transport)) s.path = "/mqtt";  // unused; keep sane
  if (!isValidWebSocketPath(s.path)) return "invalid WebSocket path (e.g. /mqtt)";
  if (!caIn.empty() && !caPemParses(caIn)) {
    return "invalid CA certificate (one PEM CERTIFICATE, max 3000 chars)";
  }
  return nullptr;
}

// Keep the stored password when the field is blank, but ONLY for the same host
// and user and never over a weaker transport (passwordCarriesOver): it is never
// sent to another broker or in the clear. clear_password forces empty.
std::string resolveMqttPassword(JsonVariant& json, const std::string& typed,
                                const MqttSettings& cur, const MqttSettings& next) {
  if (json["clear_password"] | false) return std::string();
  if (!typed.empty()) return typed;
  return passwordCarriesOver(cur, next) ? cur.pass : std::string();
}

// Whether these settings may be saved with the device password that was typed, and
// whether that one becomes the stored one (`choose`). nullptr, or what to report.
const char* checkDevicePassword(const ConfigData& cur, const MqttSettings& next,
                                const std::string& typed, bool& choose) {
  // Remote START: needs the user's device password (the first time, the one
  // typed becomes it). See authorizeIgnitionChange.
  switch (authorizeIgnitionChange(cur.mqtt, next, cur.devicePassword, typed)) {
    case IgnitionAuth::kAllowed:
      break;
    case IgnitionAuth::kSetPassword:
      choose = true;
      return nullptr;
    case IgnitionAuth::kBadLength:
      return "choose a device password (8-64 characters) to allow remote START";
    case IgnitionAuth::kWrongPassword:
      return "wrong device password";
  }
  // None set yet and one typed while not allowing remote START: keep it anyway
  // (choosing it ahead of time is what the field invites).
  if (cur.devicePassword.empty() && !typed.empty()) {
    if (!devicePasswordLengthOk(typed)) return "a device password needs 8-64 characters";
    choose = true;
  }
  return nullptr;
}

}  // namespace

// --- Reading ---------------------------------------------------------------------------

void WebServer::sendConfig(AsyncWebServerRequest* req) {
  const ConfigData c = deps_.config->get();
  JsonDocument doc;
  doc["target_mac"] = c.targetMac;
  doc["run_limit_min"] = c.runLimitMinutes;
  doc["wifi_ssid"] = c.wifiSsid;
  doc["timezone"] = c.timezone;
  doc["ntp_server"] = c.ntpServer;
  doc["hostname"] = c.hostname;
  JsonObject mqtt = doc["mqtt"].to<JsonObject>();
  mqtt["enabled"] = c.mqtt.enabled;
  mqtt["host"] = c.mqtt.host;
  mqtt["port"] = c.mqtt.port;
  mqtt["transport"] = c.mqtt.transport;
  mqtt["path"] = c.mqtt.path;
  mqtt["user"] = c.mqtt.user;
  mqtt["base_topic"] = c.mqtt.baseTopic;
  mqtt["allow_remote_ignition"] = c.mqtt.allowRemoteIgnition;
  mqtt["has_password"] = !c.mqtt.pass.empty();  // never echo the secret
  mqtt["has_ca"] = !c.mqtt.caPem.empty();
  mqtt["skip_hostname_check"] = c.mqtt.skipHostnameCheck;
  mqtt["tls_supported"] = kMqttTlsSupported;  // build capability (WRAITH_MQTT_TLS)
  doc["device_password_set"] = !c.devicePassword.empty();  // never the value
  sendDoc(req, doc);
}

void WebServer::sendWifiScan(AsyncWebServerRequest* req) {
  // A Wi-Fi scan hops channels on the radio BLE shares: never start one while
  // fog is running (or a program may fire), so it can't disturb the link a
  // STOP depends on. The cached list is still returned.
  const bool busy = fogBusy();
  if (!busy) deps_.wifi->startScan(req->hasParam("force"));  // Scan sends ?force=1
  JsonDocument doc;
  doc["scanning"] = !busy && deps_.wifi->scanRunning();
  doc["busy"] = busy;
  JsonArray arr = doc["networks"].to<JsonArray>();
  for (const auto& n : deps_.wifi->scanResults()) {
    JsonObject o = arr.add<JsonObject>();
    o["ssid"] = n.ssid;
    o["rssi"] = n.rssi;
    o["secure"] = n.secure;
  }
  sendDoc(req, doc);
}

// --- Saving ----------------------------------------------------------------------------

void WebServer::handleMqtt(AsyncWebServerRequest* req, JsonVariant& json) {
  const std::string bad = mqttFieldError(json);
  if (!bad.empty()) {
    sendResult(req, false, bad.c_str());
    return;
  }
  MqttSettings next;
  std::string caIn;
  if (const char* err = parseMqttForm(json, next, caIn)) {
    sendResult(req, false, err);
    return;
  }
  const ConfigData cur = deps_.config->get();
  // CA: a pasted one replaces, clear_ca removes, blank keeps the stored one.
  next.caPem = (json["clear_ca"] | false) ? std::string()
                                          : (caIn.empty() ? cur.mqtt.caPem : caIn);
  if (next.enabled && mqttTransportIsTls(next.transport) && next.caPem.empty()) {
    sendResult(req, false, "TLS needs the broker's CA certificate");
    return;
  }
  const std::string devicePass = json["device_password"] | "";
  bool choseDevicePassword = false;
  if (const char* err = checkDevicePassword(cur, next, devicePass, choseDevicePassword)) {
    sendResult(req, false, err);
    return;
  }
  if (choseDevicePassword && !deps_.config->setDevicePassword(devicePass)) {
    sendResult(req, false, "could not store the device password");
    return;
  }
  const std::string typed = (json["pass"] | "");
  next.pass = resolveMqttPassword(json, typed, cur.mqtt, next);
  // Dropping a stored password silently looks like "the save lost my
  // password", so say so (the UI asks the user to re-enter it).
  const bool passwordCleared = typed.empty() && !cur.mqtt.pass.empty() && next.pass.empty();
  if (!deps_.config->setMqtt(next)) {
    // Don't leave a just-chosen device password behind a failed save.
    if (choseDevicePassword) deps_.config->setDevicePassword("");
    sendResult(req, false, "could not save the MQTT settings");
    return;
  }
  // MQTT settings apply at boot, so reboot server-side right away: revoking remote
  // ignition must not depend on the client sending a reboot, nor on there being
  // memory for the reply.
  rebootPending_ = true;
  JsonDocument doc;
  doc["ok"] = true;
  if (passwordCleared) doc["password_cleared"] = true;
  sendDoc(req, doc);
}

// {timezone, ntp_server}; without ntp_server the stored one is kept.
void WebServer::handleTime(AsyncWebServerRequest* req, JsonVariant& json) {
  const std::string bad = jsonFieldError(
      json, {{"timezone", JsonType::kString}, {"ntp_server", JsonType::kString, false}});
  if (!bad.empty()) {
    sendResult(req, false, bad.c_str());
    return;
  }
  const std::string tz = json["timezone"].as<const char*>();
  const std::string ntp =
      json["ntp_server"].isNull() ? deps_.config->get().ntpServer
                                  : std::string(json["ntp_server"].as<const char*>());
  if (tz.size() > kMaxTimezone || ntp.size() > kMaxNtpServer) {
    sendResult(req, false, "value too long");
    return;
  }
  const bool ok = deps_.config->setTime(tz, ntp);
  // What is stored now, not `tz` (an empty one means the default). A new NTP
  // server takes effect on the next reboot; the time zone is live.
  if (ok && deps_.time != nullptr) deps_.time->applyTimezone(deps_.config->timezone());
  sendResult(req, ok, "could not save the time settings");
}

void WebServer::handleHostname(AsyncWebServerRequest* req, JsonVariant& json) {
  const std::string bad = jsonFieldError(json, {{"hostname", JsonType::kString}});
  if (!bad.empty()) {
    sendResult(req, false, bad.c_str());
    return;
  }
  if (!deps_.config->setHostname(json["hostname"].as<const char*>())) {
    sendResult(req, false, "could not save the name");
    return;
  }
  // Live re-register ("" -> the auto name). Report the effective name: a
  // page open on the OLD <name>.local fails the Host check from now on, so
  // the UI must move to the new one.
  deps_.wifi->setHostname(deps_.config->get().hostname);
  JsonDocument doc;
  doc["ok"] = true;
  doc["hostname"] = deps_.wifi->hostname();
  sendDoc(req, doc);
}

void WebServer::registerSettingsRoutes() {
  onGet("/api/status", [this](AsyncWebServerRequest* req) {
    req->send(200, "application/json", buildStatusJson().c_str());
  });
  onGet("/api/config", [this](AsyncWebServerRequest* req) { sendConfig(req); });
  onGet("/api/wifi/scan", [this](AsyncWebServerRequest* req) { sendWifiScan(req); });

  onJson("/api/wifi/connect", [this](AsyncWebServerRequest* req, JsonVariant& json) {
    const std::string bad =
        jsonFieldError(json, {{"ssid", JsonType::kString}, {"pass", JsonType::kString}});
    if (!bad.empty()) {
      sendResult(req, false, bad.c_str());
      return;
    }
    // Do NOT persist here: tryConnect() stages the creds and the Wi-Fi
    // manager saves them only after got-IP, so a typo can't clobber the
    // known-good saved network.
    const bool ok = deps_.wifi->tryConnect(json["ssid"].as<const char*>(),
                                           json["pass"].as<const char*>());
    sendResult(req, ok, "invalid credentials");
  });
  onJson("/api/mqtt",
         [this](AsyncWebServerRequest* req, JsonVariant& json) { handleMqtt(req, json); },
         kMaxMqttBodyBytes);  // room for a pasted CA certificate
  onJson("/api/time",
         [this](AsyncWebServerRequest* req, JsonVariant& json) { handleTime(req, json); });
  onJson("/api/hostname",
         [this](AsyncWebServerRequest* req, JsonVariant& json) { handleHostname(req, json); });
}

void WebServer::registerSystemRoutes() {
  onPost("/api/reboot", [this](AsyncWebServerRequest* req) {
    rebootPending_ = true;
    sendResult(req, true);
  });
  // Forget the saved network and restart into the setup portal (onboarding a
  // phone again, or moving to another network). Everything else is kept.
  // Refused while fog runs, like OTA: the reboot would cut the machine link.
  onPost("/api/wifi/forget", [this](AsyncWebServerRequest* req) {
    if (fogBusy()) {
      sendResult(req, false, "fog is running");
      return;
    }
    const bool ok = deps_.config->clearWifi();
    if (ok) rebootPending_ = true;
    sendResult(req, ok, "could not clear the saved network");
  });
  onPost("/api/factory_reset", [this](AsyncWebServerRequest* req) {
    const bool ok = deps_.config->factoryReset();
    if (ok) rebootPending_ = true;
    sendResult(req, ok, "reset failed");
  });
}

}  // namespace fogger
