// test_storage.cpp — saved settings (src/config.cpp) against flash that fails or
// loses power part-way, over a stand-in for NVS that outlives the Config object.
#include "check.h"
#include "config.h"

namespace {

using fogger::Config;
using fogger::ConfigData;
using fogger::MqttSettings;

constexpr int kMoreWritesThanAnySaveNeeds = 20;

// What the next boot would read.
ConfigData afterRestart() {
  Config c;
  g_nvs.writesLeft = -1;
  CHECK(c.begin());
  return c.get();
}

MqttSettings brokerA() {
  MqttSettings m;
  m.enabled = true;
  m.host = "a.lan";
  m.port = 1883;
  m.user = "alice";
  m.pass = "secret-a";
  m.baseTopic = "wraith";
  m.allowRemoteIgnition = true;
  return m;
}

void testDefaultsAndRoundTrip() {
  g_nvs = FakeNvs{};
  Config c;
  CHECK(c.begin());
  CHECK(c.get().runLimitMinutes == 10);
  CHECK(!c.timezoneChosen());
  CHECK(c.setRunLimitMinutes(25));
  CHECK(c.setTargetMac("70:19:88:B1:22:50"));
  CHECK(c.setWifi("Home", "pass word"));
  CHECK(c.setTime("CET-1CEST,M3.5.0,M10.5.0/3", "ntp.lan"));
  CHECK(c.setMqtt(brokerA()));
  const ConfigData d = afterRestart();
  CHECK(d.runLimitMinutes == 25);
  CHECK(d.targetMac == "70:19:88:B1:22:50");
  CHECK(d.wifiSsid == "Home" && d.wifiPass == "pass word");
  CHECK(d.timezone == "CET-1CEST,M3.5.0,M10.5.0/3" && d.ntpServer == "ntp.lan");
  CHECK(d.timezoneChosen);
  CHECK(d.mqtt.host == "a.lan" && d.mqtt.pass == "secret-a" && d.mqtt.allowRemoteIgnition);
}

void testBadValuesAreRefused() {
  g_nvs = FakeNvs{};
  Config c;
  CHECK(c.begin());
  CHECK(!c.setRunLimitMinutes(0));
  CHECK(!c.setRunLimitMinutes(121));
  CHECK(!c.setTargetMac("not a mac"));
  CHECK(!c.setWifi(std::string(33, 'x'), ""));
  CHECK(g_nvs.strings.empty() && g_nvs.numbers.empty());
}

// Clearing a value whose write fails must be reported, not mistaken for "empty".
void testFailedClearIsReported() {
  g_nvs = FakeNvs{};
  Config c;
  CHECK(c.begin());
  CHECK(c.setWifi("Home", "password"));
  CHECK(c.setTargetMac("70:19:88:B1:22:50"));
  CHECK(c.setDevicePassword("device-password"));
  g_nvs.writesLeft = 0;
  CHECK(!c.clearWifi());
  CHECK(!c.setTargetMac(""));
  CHECK(!c.setDevicePassword(""));
  // ... and what is used now is what the next start will use.
  CHECK(c.get().wifiSsid == "Home");
  CHECK(c.get().targetMac == "70:19:88:B1:22:50");
  const ConfigData d = afterRestart();
  CHECK(d.wifiSsid == "Home" && d.targetMac == "70:19:88:B1:22:50");
  CHECK(d.devicePassword == "device-password");
}

void testClearingWorksAndTwiceIsFine() {
  g_nvs = FakeNvs{};
  Config c;
  CHECK(c.begin());
  CHECK(c.setWifi("Home", "password"));
  CHECK(c.clearWifi());
  CHECK(c.clearWifi());
  CHECK(afterRestart().wifiSsid.empty());
  CHECK(afterRestart().wifiPass.empty());
}

// Stop the save after every possible number of writes. Whatever is left must
// never allow remote ignition on a broker nobody allowed it for, nor pair the old
// broker's password with the new broker.
void testInterruptedBrokerChangeIsNeverMorePermissive() {
  MqttSettings next = brokerA();
  next.host = "b.lan";
  next.user = "bob";
  next.pass = "secret-b";
  next.allowRemoteIgnition = false;
  int failures = 0;
  for (int writes = 0; writes < kMoreWritesThanAnySaveNeeds; ++writes) {
    g_nvs = FakeNvs{};
    Config c;
    CHECK(c.begin());
    CHECK(c.setMqtt(brokerA()));
    g_nvs.writesLeft = writes;
    const bool saved = c.setMqtt(next);
    if (!saved) ++failures;
    const MqttSettings used = c.get().mqtt;
    const MqttSettings left = afterRestart().mqtt;
    CHECK(used.host == left.host && used.pass == left.pass);
    CHECK(used.allowRemoteIgnition == left.allowRemoteIgnition);
    const bool changed = left.host != "a.lan" || left.user != "alice";
    if (changed) CHECK(!left.allowRemoteIgnition);
    if (changed) CHECK(left.pass != "secret-a");
    if (saved) CHECK(left.host == "b.lan" && left.pass == "secret-b");
  }
  CHECK(failures > 5);  // the failures really happened
}

void testInterruptedGrantStaysOff() {
  MqttSettings next = brokerA();
  next.host = "b.lan";
  for (int writes = 0; writes < kMoreWritesThanAnySaveNeeds; ++writes) {
    g_nvs = FakeNvs{};
    Config c;
    CHECK(c.begin());
    CHECK(c.setMqtt(brokerA()));
    g_nvs.writesLeft = writes;
    const bool saved = c.setMqtt(next);
    const MqttSettings left = afterRestart().mqtt;
    // Allowed again only once everything else is in place.
    if (left.host != "a.lan") CHECK(left.allowRemoteIgnition == saved);
  }
}

void testBuildFloorOnlyRises() {
  g_nvs = FakeNvs{};
  Config c;
  CHECK(c.begin());
  CHECK(c.bumpMinBuild(200));
  CHECK(c.bumpMinBuild(100));
  CHECK(afterRestart().minBuild == 200);
}

}  // namespace

int main() {
  testDefaultsAndRoundTrip();
  testBadValuesAreRefused();
  testFailedClearIsReported();
  testClearingWorksAndTwiceIsFine();
  testInterruptedBrokerChangeIsNeverMorePermissive();
  testInterruptedGrantStaysOff();
  testBuildFloorOnlyRises();
  return finishSuite("storage");
}
