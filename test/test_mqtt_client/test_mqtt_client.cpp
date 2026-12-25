// test_mqtt_client.cpp — the MQTT client (src/mqtt_ha.cpp) against a stand-in
// broker: what it announces, what it obeys, and what it reports without a machine.
#include <ArduinoJson.h>
#include <freertos/task.h>
#include <mqtt_client.h>

#include "check.h"
#include "machine_sim.h"
#include "mqtt_ha.h"

namespace {

using fogger::FoggerSnapshot;
using fogger::MqttHa;
using fogger::MqttHaConfig;

constexpr char kStatus[] = "wraith/dev/status";
constexpr char kState[] = "wraith/dev/state";
constexpr char kFogSet[] = "wraith/dev/fog/set";

struct Client {
  MqttHa mqtt;
  int starts = 0, stops = 0, powerOffs = 0;
  long density = -1, fan = -1;

  explicit Client(bool allowRemote) {
    g_mqttFake = FakeMqtt{};
    g_onTaskDelay = nullptr;
    MqttHaConfig cfg;
    cfg.broker.enabled = true;
    cfg.broker.host = "broker.lan";
    cfg.broker.baseTopic = "wraith";
    cfg.broker.allowRemoteIgnition = allowRemote;
    cfg.deviceId = "dev";
    mqtt.onCommands([this] { return ++starts > 0; }, [this] { return ++stops > 0; },
                    [this](uint32_t v) { density = v; return true; },
                    [this](uint8_t v) { fan = v; return true; },
                    [this] { return ++powerOffs > 0; });
    CHECK(mqtt.begin(cfg));
    mqtt.setNetworkUp(true);
  }
  // Let the publisher task run for `ms`.
  void run(uint32_t ms) {
    g_taskEndsAtMs = g_nowMs + ms;
    try {
      g_taskBody();
    } catch (const FakeTaskEnd&) {
    }
  }
  void connect() {
    g_mqttFake.event(MQTT_EVENT_CONNECTED);
    g_mqttFake.answerSubscribe(true);
  }
};

FoggerSnapshot fogging() {
  FoggerSnapshot s;
  s.connected = true;
  s.link = fogger::LinkState::kConnected;
  s.rssi = -60;
  s.framesParsed = 1;
  s.status.valid = true;
  s.status.outputActive = 1;
  s.status.density = 25000;
  s.status.fan = 70;
  return s;
}

JsonDocument lastState() {
  JsonDocument doc;
  CHECK(!deserializeJson(doc, g_mqttFake.last(kState)));
  return doc;
}

void testOnlineOnlyOnceSubscribed() {
  Client c(false);
  c.run(200);
  g_mqttFake.event(MQTT_EVENT_CONNECTED);
  c.run(1000);
  CHECK(g_mqttFake.asked.size() == 4);
  CHECK(g_mqttFake.last(kStatus) == "(none)");
  CHECK(!c.mqtt.connected());
  g_mqttFake.answerSubscribe(true);
  c.run(200);
  CHECK(g_mqttFake.last(kStatus) == "online");
  CHECK(c.mqtt.connected());
}

void testSubscriptionIsRetried() {
  Client c(false);
  g_mqttFake.failSubscribe = true;
  g_mqttFake.event(MQTT_EVENT_CONNECTED);
  c.run(12000);
  CHECK(g_mqttFake.subscribeCalls >= 3);
  CHECK(!c.mqtt.connected());
  g_mqttFake.failSubscribe = false;
  c.run(6000);
  g_mqttFake.answerSubscribe(true);
  c.run(200);
  CHECK(c.mqtt.connected());
  const int asked = g_mqttFake.subscribeCalls;
  c.run(20000);
  CHECK(g_mqttFake.subscribeCalls == asked);  // and then left alone
}

void testRefusedSubscriptionIsReported() {
  Client c(false);
  g_mqttFake.event(MQTT_EVENT_CONNECTED);
  g_mqttFake.answerSubscribe(false);
  c.run(1000);
  CHECK(!c.mqtt.connected());
  CHECK(g_mqttFake.last(kStatus) == "(none)");
  CHECK(c.mqtt.lastError().find("refuses") != std::string::npos);
  c.run(6000);  // the access rules may get fixed
  g_mqttFake.answerSubscribe(true);
  CHECK(c.mqtt.connected());
  CHECK(c.mqtt.lastError().empty());
}

void testReconnectSubscribesAgain() {
  Client c(false);
  c.connect();
  CHECK(c.mqtt.connected());
  g_mqttFake.event(MQTT_EVENT_DISCONNECTED);
  CHECK(!c.mqtt.connected());
  const int asked = g_mqttFake.subscribeCalls;
  g_mqttFake.event(MQTT_EVENT_CONNECTED);
  CHECK(g_mqttFake.subscribeCalls == asked + 1);
  CHECK(!c.mqtt.connected());
}

void testStateWithoutAMachineIsUnknown() {
  Client c(true);
  c.mqtt.publishState(fogging());
  c.connect();
  c.run(2000);
  JsonDocument on = lastState();
  CHECK(on["fog"] == "ON" && on["density"] == 25000 && on["rssi"] == -60);
  // The machine goes out of range while fogging.
  c.mqtt.publishState(FoggerSnapshot{});
  c.run(1200);
  JsonDocument off = lastState();
  for (const char* key : {"fog", "density", "fan", "batt_min", "charger", "fault", "rssi"}) {
    CHECK(off.as<JsonObject>()[key].is<JsonVariant>());  // present ...
    CHECK(off[key].isNull());                            // ... and unknown
  }
  CHECK(off["connected"] == false);
  // Every template used in discovery has its key, so none fails in Home Assistant.
  for (const FakeMqtt::Message& m : g_mqttFake.sent) {
    const std::string mark = "value_json.";
    const size_t at = m.payload.find(mark);
    if (at == std::string::npos) continue;
    const size_t from = at + mark.size();
    const std::string key = m.payload.substr(from, m.payload.find(' ', from) - from);
    if (key != "time") CHECK(off.as<JsonObject>()[key.c_str()].is<JsonVariant>());
  }
}

void testUnchangedStateGoesOutAsAHeartbeatOnly() {
  Client c(false);
  c.connect();
  g_onTaskDelay = [&] { c.mqtt.publishState(FoggerSnapshot{}); };
  c.run(500);
  const size_t before = g_mqttFake.sent.size();
  c.run(30000);
  const size_t sent = g_mqttFake.sent.size() - before;
  CHECK(sent >= 5 && sent <= 7);  // every 5 s
}

void testCommands() {
  Client c(true);
  c.connect();
  g_mqttFake.command(kFogSet, "ON");
  g_mqttFake.command(kFogSet, "off");
  g_mqttFake.command("wraith/dev/power/set", "OFF");
  g_mqttFake.command("wraith/dev/density/set", "999999");
  g_mqttFake.command("wraith/dev/fan/set", "999");
  CHECK(c.starts == 1 && c.stops == 1 && c.powerOffs == 1);
  CHECK(c.density == fogger::kDensityMax && c.fan == 255);
  // Never from a stored message, a stray value or another device's topic.
  g_mqttFake.command(kFogSet, "ON", /*retained=*/true);
  g_mqttFake.command(kFogSet, "ONN");
  g_mqttFake.command("wraith/other/fog/set", "ON");
  g_mqttFake.command("wraith/dev/density/set", "-5");
  CHECK(c.starts == 1);
  CHECK(c.density == fogger::kDensityMax);
}

void testWithoutRemoteControlOnlyStopWorks() {
  Client c(false);
  c.connect();
  g_mqttFake.command(kFogSet, "ON");
  g_mqttFake.command("wraith/dev/density/set", "20000");
  g_mqttFake.command("wraith/dev/fan/set", "80");
  CHECK(c.starts == 0 && c.density == -1 && c.fan == -1);
  g_mqttFake.command(kFogSet, "OFF");
  g_mqttFake.command("wraith/dev/power/set", "OFF");
  CHECK(c.stops == 1 && c.powerOffs == 1);
  // No switch is offered then; an empty retained config removes an old one.
  CHECK(g_mqttFake.last("homeassistant/switch/dev/fog/config").empty());
  CHECK(!g_mqttFake.last("homeassistant/button/dev/stop/config").empty());
}

}  // namespace

int main() {
  testOnlineOnlyOnceSubscribed();
  testSubscriptionIsRetried();
  testRefusedSubscriptionIsReported();
  testReconnectSubscribesAgain();
  testStateWithoutAMachineIsUnknown();
  testUnchangedStateGoesOutAsAHeartbeatOnly();
  testCommands();
  testWithoutRemoteControlOnlyStopWorks();
  return finishSuite("MQTT client");
}
