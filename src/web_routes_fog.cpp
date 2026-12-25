// web_routes_fog.cpp — fog, programs, density / fan and choosing the machine.
// See web_server.h.
#include <esp_timer.h>

#include "json_fields.h"
#include "web_server.h"

namespace fogger {
namespace {

// A fog/program START must follow POST /api/fog/arm within this window.
constexpr uint32_t kArmWindowMs = 8000;

constexpr double kMaxProgramSec = 3600;  // the sequencer clamps further
constexpr long kMaxRepeatsAsked = 65535;
constexpr double kMaxDensityAsked = 100000;  // the frame builders clamp to the real ranges
constexpr double kMaxFanAsked = 255;

double limitTo(double v, double max) { return v < 0 ? 0 : (v > max ? max : v); }

}  // namespace

// --- Arm, start, stop ---------------------------------------------------------------

bool WebServer::consumeArm() {
  // 64-bit microsecond clock (never wraps): valid only within the window after
  // arming, never again once it has passed.
  const int64_t elapsedUs = esp_timer_get_time() - armStartUs_;
  const bool ok = armed_ && elapsedUs >= 0 &&
                  elapsedUs < static_cast<int64_t>(kArmWindowMs) * 1000;
  armed_ = false;  // single-use, whether or not it was still valid
  return ok;
}

const char* WebServer::startRefusal() {
  const bool armed = consumeArm();
  if (deps_.ota->isActive()) return "an update is in progress";
  return armed ? nullptr : "not armed";
}

bool WebServer::fogBusy() const {
  return deps_.fogger->snapshot().status.isFogging() || deps_.fogger->fogExpected() ||
         (deps_.seq != nullptr && deps_.seq->running());
}

void WebServer::handleStart(AsyncWebServerRequest* req) {
  if (const char* refusal = startRefusal()) {
    sendResult(req, false, refusal);
    return;
  }
  if (deps_.seq != nullptr) deps_.seq->cancel();  // manual control takes over
  sendResult(req, deps_.fogger->requestFogStart(), "not connected");
}

// Both stop routes. stop() (not cancel()) ends any program and latches STOP
// atomically under the sequencer lock, so a racing program start can't outlive it.
void WebServer::handleStop(AsyncWebServerRequest* req) {
  armed_ = false;  // a start confirmed before this STOP must not follow it
  if (deps_.seq != nullptr) deps_.seq->stop();
  const bool sentNow = deps_.fogger->requestFogStop();
  JsonDocument doc;
  doc["ok"] = true;
  // No link: the STOP waits and goes out when the machine reconnects.
  if (!sentNow) doc["queued"] = true;
  sendDoc(req, doc);
}

void WebServer::handleProgramStart(AsyncWebServerRequest* req, JsonVariant& json) {
  // A program ignites fog, so it needs the same single-use arm as fog/start.
  if (const char* refusal = startRefusal()) {
    sendResult(req, false, refusal);
    return;
  }
  if (deps_.seq == nullptr) {
    sendResult(req, false, "no sequencer");
    return;
  }
  const std::string bad = jsonFieldError(json, {{"on_sec", JsonType::kNumber},
                                                {"off_sec", JsonType::kNumber},
                                                {"repeats", JsonType::kInteger},
                                                {"density", JsonType::kInteger, false},
                                                {"fan", JsonType::kInteger, false}});
  if (!bad.empty()) {
    sendResult(req, false, bad.c_str());
    return;
  }
  // Checked in wide types before narrowing (the Sequencer re-clamps). 0 repeats
  // means "until stopped", so a negative number must not turn into it.
  const double on = json["on_sec"].as<double>();
  const double off = json["off_sec"].as<double>();
  const long repeats = json["repeats"].as<long>();
  const long density = json["density"] | 0L;
  const long fan = json["fan"] | 0L;
  if (on < 0 || off < 0 || repeats < 0 || density < 0 || fan < 0) {
    sendResult(req, false, "values can't be negative");
    return;
  }
  FogProgram p;
  p.onMs = static_cast<uint32_t>(limitTo(on, kMaxProgramSec) * 1000);
  p.offMs = static_cast<uint32_t>(limitTo(off, kMaxProgramSec) * 1000);
  p.repeats = static_cast<uint16_t>(repeats > kMaxRepeatsAsked ? kMaxRepeatsAsked : repeats);
  p.density = static_cast<uint32_t>(limitTo(density, kMaxDensityAsked));
  p.fan = static_cast<uint8_t>(limitTo(fan, kMaxFanAsked));
  sendResult(req, deps_.seq->start(p), "not connected");
}

void WebServer::registerFogRoutes() {
  // START is a server-enforced two-step: the client must POST /api/fog/arm
  // within kArmWindowMs first, so a single stray request can never ignite fog.
  onPost("/api/fog/arm", [this](AsyncWebServerRequest* req) {
    if (deps_.ota->isActive()) {
      sendResult(req, false, "an update is in progress");
      return;
    }
    armed_ = true;
    armStartUs_ = esp_timer_get_time();
    sendResult(req, true);
  });
  onPost("/api/fog/start", [this](AsyncWebServerRequest* req) { handleStart(req); });
  // STOP stays always-available to our UI.
  onPost("/api/fog/stop", [this](AsyncWebServerRequest* req) { handleStop(req); });
  onPost("/api/program/stop", [this](AsyncWebServerRequest* req) { handleStop(req); });
  onJson("/api/program/start", [this](AsyncWebServerRequest* req, JsonVariant& json) {
    handleProgramStart(req, json);
  });

  // Longest fog run, in minutes (JSON {minutes}). Applies at once.
  onJson("/api/fog/limit", [this](AsyncWebServerRequest* req, JsonVariant& json) {
    const JsonVariant v = json["minutes"];
    if (!v.is<int>() || !isValidRunLimitMinutes(v.as<int>())) {
      sendResult(req, false, "enter whole minutes, 1 to 120");
      return;
    }
    const uint16_t minutes = static_cast<uint16_t>(v.as<int>());
    const bool ok = deps_.config->setRunLimitMinutes(minutes);
    if (ok) deps_.fogger->setRunLimitMinutes(minutes);
    sendResult(req, ok, "could not store the setting");
  });

  // Density / fan (JSON {value}). Builders clamp to the verified ranges.
  onJson("/api/density", [this](AsyncWebServerRequest* req, JsonVariant& json) {
    const JsonVariant v = json["value"];
    if (!v.is<double>()) {
      sendResult(req, false, "numeric value required");
      return;
    }
    const double value = limitTo(v.as<double>(), kMaxDensityAsked);
    sendResult(req, deps_.fogger->requestDensity(static_cast<uint32_t>(value)), "not connected");
  });
  onJson("/api/fan", [this](AsyncWebServerRequest* req, JsonVariant& json) {
    const JsonVariant v = json["value"];
    if (!v.is<double>()) {
      sendResult(req, false, "numeric value required");
      return;
    }
    const double value = limitTo(v.as<double>(), kMaxFanAsked);
    sendResult(req, deps_.fogger->requestFan(static_cast<uint8_t>(value)), "not connected");
  });
}

// --- Machines -------------------------------------------------------------------------

// Choose a machine, or none (mac ""). A program must not keep pulsing across it:
// stop() (not cancel()) latches a STOP, so fog ends even when the same connected
// machine is chosen again (a no-op in the BLE layer). On a switch the BLE layer
// also makes sure the old machine has its STOP before dropping the link.
void WebServer::handleSelectMachine(AsyncWebServerRequest* req, const std::string& mac,
                                    bool abandonStop) {
  if (deps_.seq != nullptr && deps_.seq->running()) deps_.seq->stop();
  switch (deps_.fogger->setTarget(mac, abandonStop)) {
    case TargetResult::kAccepted:
      break;
    case TargetResult::kUnavailable:
      sendResult(req, false, "Bluetooth is not running");
      return;
    case TargetResult::kStopPending: {
      // It may still be fogging, and only this machine's STOP can end that. The
      // page asks, then sends the request again with "force".
      const std::string error = "a STOP for " + deps_.fogger->targetMac() + " is still pending";
      JsonDocument doc;
      doc["ok"] = false;
      doc["error"] = error;
      doc["stop_pending"] = true;
      sendDoc(req, doc, 409);
      return;
    }
  }
  sendResult(req, deps_.config->setTargetMac(mac),
             "done, but it could not be stored: it lasts until the next restart");
}

void WebServer::registerMachineRoutes() {
  onGet("/api/machines", [this](AsyncWebServerRequest* req) {
    JsonDocument doc;
    doc["target"] = deps_.fogger->targetMac();
    JsonArray arr = doc["machines"].to<JsonArray>();
    for (const auto& m : deps_.fogger->discoveredMachines()) {
      JsonObject o = arr.add<JsonObject>();
      o["mac"] = m.mac;
      o["name"] = m.name;
      o["rssi"] = m.rssi;
    }
    sendDoc(req, doc);
  });

  onJson("/api/machine/select", [this](AsyncWebServerRequest* req, JsonVariant& json) {
    const std::string bad = jsonFieldError(
        json, {{"mac", JsonType::kString}, {"force", JsonType::kBool, false}});
    if (!bad.empty()) {
      sendResult(req, false, bad.c_str());
      return;
    }
    const std::string mac = json["mac"].as<const char*>();
    if (mac.empty() || !Config::isValidMac(mac)) {
      sendResult(req, false, "invalid MAC");
      return;
    }
    handleSelectMachine(req, mac, json["force"] | false);
  });

  // Clear the choice, so it won't auto-reconnect on boot, and go back to
  // discover-only.
  onPost("/api/machine/disconnect", [this](AsyncWebServerRequest* req) {
    handleSelectMachine(req, "", req->hasParam("force"));
  });

  // One-way: afterwards only the machine's own button powers it on, so the UI
  // confirms first. A running program ends first so it can't fire again.
  onPost("/api/machine/power_off", [this](AsyncWebServerRequest* req) {
    if (!deps_.fogger->connected()) {  // nothing to switch off; no "powered off"
      sendResult(req, false, "not connected");
      return;
    }
    if (deps_.seq != nullptr && deps_.seq->running()) deps_.seq->stop("powered off");
    sendResult(req, deps_.fogger->requestPowerOff(), "not connected");
  });
}

}  // namespace fogger
