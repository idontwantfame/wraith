// test_firmware.cpp — the whole firmware: the real setup() and loop() from
// src/main.cpp over the stand-ins and the model machine. main.cpp keeps its
// objects for the life of the program, so every test boots in a process of its own.
#include <esp_ota_ops.h>
#include <esp_timer.h>
#include <freertos/task.h>
#include <mqtt_client.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <new>

#include "web_client.h"

void setup();
void loop();

static bool g_heapIsFull = false;
void* operator new(size_t n) {
  if (g_heapIsFull) throw std::bad_alloc();
  void* p = std::malloc(n);
  if (p == nullptr) throw std::bad_alloc();
  return p;
}
[[gnu::noinline]] void operator delete(void* p) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {

using namespace sim;

constexpr uint32_t kThisBuild = 2612010000u;  // src_fw_version.cpp

// What is in flash before the start: machine A chosen, the home network saved.
void store(uint16_t limitMinutes = 10) {
  g_nvs = FakeNvs{};
  fogger::Config c;
  CHECK(c.begin());
  CHECK(c.setTargetMac(kMachineA));
  CHECK(c.setWifi("Home", "password"));
  CHECK(c.setRunLimitMinutes(limitMinutes));
  WiFi.inRange = "Home";
  WiFi.password = "password";
}

uint32_t storedFloor() {
  const auto it = g_nvs.numbers.find("min_build");
  return it == g_nvs.numbers.end() ? 0 : it->second;
}

void pass() {
  advance(kTickMs);
  for (auto& [mac, machine] : g_world.machines) {
    if (!g_world.scan.running || !machine.reachable) continue;
    NimBLEAdvertisedDevice device;
    device.mac = mac;
    g_world.scan.callbacks->onResult(&device);
  }
  loop();
}
void run(uint32_t ms) {
  const uint32_t end = g_nowMs + ms;
  while (static_cast<int32_t>(end - g_nowMs) > 0) pass();
}
bool restartsWithin(uint32_t ms) {
  try {
    run(ms);
  } catch (const FakeRestart&) {
    return true;
  }
  return false;
}
void startFog(Machine& m) {
  CHECK(sendRequest(HTTP_POST, "/api/fog/arm").ok());
  CHECK(sendRequest(HTTP_POST, "/api/fog/start").ok());
  run(1500);
  CHECK(m.output);
}

void testTheStoredLimitAppliesFromTheStart() {
  Machine& m = reset();
  store(/*limitMinutes=*/2);
  setup();
  run(3000);
  startFog(m);
  run(2 * kMinute - 5 * kSecond);
  CHECK(m.output);
  run(8 * kSecond);
  CHECK(!m.output);
}

void testStartingUpEndsFogAndNeverStartsIt() {
  Machine& m = reset();
  store();
  m.output = m.wanted = true;  // left running by a controller that lost power
  setup();
  run(5000);
  CHECK(!m.output && m.stops >= 1 && m.starts == 0);
}

void testUpdateIsConfirmedAfterAMinute() {
  reset();
  store();
  g_imageState = ESP_OTA_IMG_PENDING_VERIFY;
  g_confirmFailures = 1;
  setup();
  run(50 * kSecond);
  CHECK(g_imageState == ESP_OTA_IMG_PENDING_VERIFY);
  CHECK(storedFloor() == 0);  // the previous firmware may still have to start
  CHECK(sendRequest(HTTP_GET, "/api/status").json["fw_confirmed"] == false);
  run(12 * kSecond);
  CHECK(g_imageState == ESP_OTA_IMG_VALID);  // the second attempt worked
  CHECK(storedFloor() == kThisBuild);
  CHECK(sendRequest(HTTP_GET, "/api/status").json["fw_confirmed"] == true);
}

void testUpdateWithoutNetworkIsNotConfirmed() {
  reset();
  store();
  WiFi.inRange = "";
  g_resetReason = ESP_RST_SW;  // as after an update: no setup network either
  g_imageState = ESP_OTA_IMG_PENDING_VERIFY;
  setup();
  run(5 * kMinute);
  CHECK(g_imageState == ESP_OTA_IMG_PENDING_VERIFY && storedFloor() == 0);
}

void testRestartFromThePageStopsFogAndConfirms() {
  Machine& m = reset();
  store();
  g_imageState = ESP_OTA_IMG_PENDING_VERIFY;
  setup();
  run(3000);
  startFog(m);
  CHECK(sendRequest(HTTP_POST, "/api/reboot").ok());
  CHECK(restartsWithin(1000));
  advance(1000);
  CHECK(!m.output);
  CHECK(g_imageState == ESP_OTA_IMG_VALID);
}

void testStuckLoopRestarts() {
  reset();
  store();
  setup();
  CHECK(g_timer.callback != nullptr && g_timerPeriodUs == 500000);
  for (int i = 0; i < 120; ++i) {
    run(1000);
    g_timer.callback(nullptr);
  }
  CHECK(g_abortReason == nullptr);
  for (int i = 0; i < 44; ++i) {
    g_nowMs += 1000;
    g_timer.callback(nullptr);
  }
  CHECK(g_abortReason == nullptr);
  g_nowMs += 2000;
  g_timer.callback(nullptr);
  CHECK(g_abortReason != nullptr);
}

void testUnansweredWriteIsCutShort() {
  Machine& m = reset();
  store();
  setup();
  run(3000);
  startFog(m);
  g_world.bridgeHangs = true;
  g_world.otherTask = [] { g_timer.callback(nullptr); };
  CHECK(sendRequest(HTTP_POST, "/api/fog/stop").ok());
  const uint32_t before = g_nowMs;
  pass();
  CHECK(g_nowMs - before < 3500);  // not the 30 s the Bluetooth stack would wait
  g_world.bridgeHangs = false;
  run(5000);
  CHECK(!m.output);  // sent again on the next link
}

// Lets the publisher task run, and returns what it published last.
JsonDocument publishedState() {
  g_taskEndsAtMs = g_nowMs + 6000;
  try {
    g_taskBody();
  } catch (const FakeTaskEnd&) {
  }
  JsonDocument state;
  deserializeJson(state, g_mqttFake.last("wraith/wraith-123456/state"));
  return state;
}

void testMqttCommands() {
  Machine& m = reset();
  store();
  {
    fogger::Config c;
    CHECK(c.begin());
    fogger::MqttSettings mqtt;
    mqtt.enabled = true;
    mqtt.host = "broker.lan";
    mqtt.allowRemoteIgnition = true;
    CHECK(c.setMqtt(mqtt));
  }
  setup();
  run(3000);
  g_mqttFake.event(MQTT_EVENT_CONNECTED);
  g_mqttFake.answerSubscribe(true);
  const std::string topic = "wraith/wraith-123456/fog/set";
  Upload up("/api/ota?sig=Good");
  up.piece("first bytes", false);
  g_mqttFake.command(topic, "ON");
  run(2000);
  CHECK(!m.output && m.starts == 0);  // never during an update
  up.disconnect();
  g_mqttFake.command(topic, "ON");
  run(2000);
  CHECK(m.output);
  CHECK(publishedState()["fog"] == "ON");
  g_mqttFake.command(topic, "OFF");
  run(2000);
  CHECK(!m.output);
  CHECK(publishedState()["fog"] == "OFF");

  // The machine goes away: Home Assistant is told so, not the last values.
  dropLink(/*stillReachable=*/false);
  run(2000);
  const JsonDocument state = publishedState();
  CHECK(state["connected"] == false && state["fog"].isNull());
}

void testSerialStop() {
  Machine& m = reset();
  store();
  setup();
  run(3000);
  startFog(m);
  Serial.in = "stop\r\n";
  run(2000);
  CHECK(!m.output);
  dropLink(/*stillReachable=*/false);
  run(500);
  Serial.out.clear();
  Serial.in = "stop\n";
  run(100);
  CHECK(Serial.out.find("its own button") != std::string::npos);
}

void testFullHeapNeverEscapesTheLoop() {
  Machine& m = reset();
  store();
  const std::string longName = "A network name of 32 characters!";
  {
    fogger::Config c;
    CHECK(c.begin());
    CHECK(c.setWifi(longName, "password"));
    WiFi.inRange = longName;
  }
  setup();
  run(3000);
  startFog(m);
  CHECK(sendRequest(HTTP_POST, "/api/fog/stop").ok());
  WiFi.inRange = "";  // the reconnect copies that name, which needs memory
  bool escaped = false;
  g_heapIsFull = true;
  try {
    for (int i = 0; i < 300; ++i) loop();
  } catch (const std::bad_alloc&) {
    escaped = true;
  }
  g_heapIsFull = false;
  CHECK(!escaped);
  run(1000);
  CHECK(!m.output);
}

void testNewNetworkIsStoredOnceItWorks() {
  reset();
  g_nvs = FakeNvs{};
  WiFi.inRange = "Home";
  WiFi.password = "password";
  setup();
  run(1000);
  Ask overSetup;
  overSetup.host = "192.168.4.1";
  overSetup.overSetupNetwork = true;
  CHECK(sendRequest(HTTP_POST, "/api/wifi/connect", R"({"ssid":"Home","pass":"password"})",
                    overSetup)
            .ok());
  run(5000);
  fogger::Config c;
  CHECK(c.begin());
  CHECK(c.get().wifiSsid == "Home" && c.get().wifiPass == "password");
}

// Runs a test in a child process; its failures become ours.
void inNewProcess(const char* name, void (*test)()) {
  std::fflush(stdout);
  const pid_t child = fork();
  if (child == 0) {
    test();
    std::fflush(stdout);
    _exit(g_failures == 0 ? 0 : 1);
  }
  int status = 0;
  waitpid(child, &status, 0);
  const bool passed = WIFEXITED(status) && WEXITSTATUS(status) == 0;
  if (!passed) std::printf("  in %s\n", name);
  CHECK(passed);
}

}  // namespace

#define RUN(test) inNewProcess(#test, test)

int main() {
  RUN(testTheStoredLimitAppliesFromTheStart);
  RUN(testStartingUpEndsFogAndNeverStartsIt);
  RUN(testUpdateIsConfirmedAfterAMinute);
  RUN(testUpdateWithoutNetworkIsNotConfirmed);
  RUN(testRestartFromThePageStopsFogAndConfirms);
  RUN(testStuckLoopRestarts);
  RUN(testUnansweredWriteIsCutShort);
  RUN(testMqttCommands);
  RUN(testSerialStop);
  RUN(testFullHeapNeverEscapesTheLoop);
  RUN(testNewNetworkIsStoredOnceItWorks);
  return finishSuite("whole firmware");
}
