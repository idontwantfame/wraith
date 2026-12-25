// test_wifi_setup.cpp — when the open setup network may appear (src/wifi_mgr.cpp).
#include <esp_system.h>

#include "check.h"
#include "wifi_mgr.h"

namespace {

using fogger::WifiConfig;
using fogger::WifiManager;
using fogger::WifiMode;

constexpr uint32_t kMinute = 60000;

WifiConfig saved(const char* ssid) {
  WifiConfig cfg;
  cfg.ssid = ssid;
  cfg.pass = "password";
  return cfg;
}

void run(WifiManager& w, uint32_t ms) {
  for (const uint32_t end = g_nowMs + ms; g_nowMs < end; g_nowMs += 100) w.loop();
}

void startUp(esp_reset_reason_t why) {
  WiFi = FakeWifi{};
  g_nowMs = 0;
  g_resetReason = why;
}

void testFirstTimeSetupOpensAfterAnyRestart() {
  for (const esp_reset_reason_t why : {ESP_RST_POWERON, ESP_RST_SW, ESP_RST_PANIC}) {
    startUp(why);
    WifiManager w;
    w.begin(saved(""));
    CHECK(w.mode() == WifiMode::kApPortal);
    run(w, 30 * kMinute);
    CHECK(w.mode() == WifiMode::kApPortal);
  }
}

void testFallbackOpensAfterPowerOn() {
  startUp(ESP_RST_POWERON);
  WifiManager w;
  w.begin(saved("Home"));
  bool opened = false;
  for (int i = 0; i < 300 && !opened; ++i) {
    run(w, 1000);
    opened = w.isPortal();
  }
  CHECK(opened);
  run(w, 30 * kMinute);
  CHECK(!w.isPortal());  // closes again
}

// A crash, or a restart somebody provokes, must not open the network again.
void testFallbackStaysClosedAfterOtherRestarts() {
  for (const esp_reset_reason_t why : {ESP_RST_SW, ESP_RST_PANIC, ESP_RST_TASK_WDT,
                                       ESP_RST_BROWNOUT, ESP_RST_EXT}) {
    startUp(why);
    WifiManager w;
    w.begin(saved("Home"));
    bool opened = false;
    for (int i = 0; i < 1800; ++i) {
      run(w, 1000);
      opened = opened || w.isPortal();
    }
    CHECK(!opened);
    WiFi.inRange = "Home";  // it kept trying: the saved network is back
    WiFi.password = "password";
    run(w, 2 * kMinute);
    CHECK(w.mode() == WifiMode::kStaConnected);
  }
}

void testCandidateIsSavedOnlyOnceItWorks() {
  startUp(ESP_RST_POWERON);
  WiFi.inRange = "Home";
  WiFi.password = "password";
  WifiManager w;
  int saves = 0;
  std::string savedSsid;
  w.onStaConnected([&](const std::string& ssid, const std::string&) {
    ++saves;
    savedSsid = ssid;
  });
  w.begin(saved(""));
  CHECK(w.tryConnect("Home", "wrong-password"));
  run(w, 5 * kMinute);
  CHECK(saves == 0);
  CHECK(w.isPortal());
  CHECK(w.tryConnect("Home", "password"));
  run(w, kMinute);
  CHECK(saves == 1 && savedSsid == "Home");
  CHECK(w.mode() == WifiMode::kStaConnected);
  CHECK((WiFi.getMode() & WIFI_AP) == 0);  // the setup network is gone
}

}  // namespace

int main() {
  testFirstTimeSetupOpensAfterAnyRestart();
  testFallbackOpensAfterPowerOn();
  testFallbackStaysClosedAfterOtherRestarts();
  testCandidateIsSavedOnlyOnceItWorks();
  return finishSuite("Wi-Fi setup");
}
