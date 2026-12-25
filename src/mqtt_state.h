// mqtt_state.h — the JSON that MQTT publishes as the controller's state.
//
// While there is no valid status frame (no link, or a silent one) everything the
// machine would tell us is null, which Home Assistant shows as "unknown". The
// last known values would look like live ones: "OFF" next to a fogging machine.
//
// Pure logic (ArduinoJson only), so it is host-tested (test/test_mqtt_client).
#pragma once

#include <ArduinoJson.h>

#include <cstdio>
#include <string>

#include "fogger_ble.h"
#include "json_out.h"

namespace fogger {

// `isoTime` is left out when empty (no clock yet).
inline std::string mqttStateJson(const FoggerSnapshot& snap, const std::string& isoTime) {
  const StatusFrame& f = snap.status;
  JsonDocument doc;
  if (f.valid) {
    char fault[8];
    snprintf(fault, sizeof(fault), "0x%04x", f.faultMirror);
    doc["fog"] = f.isFogging() ? "ON" : "OFF";
    doc["density"] = f.density;
    doc["fan"] = f.fan;
    doc["batt_min"] = f.batteryMin();
    doc["batt_a"] = f.batteryA;
    doc["batt_b"] = f.batteryB;
    doc["charger"] = f.chargerPresent ? "true" : "false";
    doc["charge_done"] = f.chargeComplete ? "true" : "false";
    doc["fault"] = fault;
  } else {
    for (const char* key : {"fog", "density", "fan", "batt_min", "batt_a", "batt_b", "charger",
                            "charge_done", "fault"}) {
      doc[key] = nullptr;
    }
  }
  doc["link"] = linkStateName(snap.link);
  if (snap.connected) {
    doc["rssi"] = snap.rssi;
  } else {
    doc["rssi"] = nullptr;
  }
  doc["connected"] = snap.connected;
  if (!isoTime.empty()) doc["time"] = isoTime;  // ISO-8601, HA timestamp device_class
  return jsonText(doc);
}

}  // namespace fogger
