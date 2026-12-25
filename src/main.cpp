// main.cpp — Wraith controller entry point.
//
// Boot order: Config(NVS) -> BLE central -> Wi-Fi (STA/portal) -> web server
// (the UI is compiled into the firmware) -> MQTT/Home Assistant. The BLE status
// callback fans telemetry out to the web WebSocket and to MQTT. A tiny serial
// fallback keeps a STOP within reach during bench work.
//
// Safety (see docs/ARCHITECTURE.md): never auto-starts fog on boot, and sends the
// machine a STOP on every new link;
// remote fog START over MQTT is gated by mqtt.allowRemoteIgnition; the web UI
// requires an explicit confirm; STOP is always one action.
#include <Arduino.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_timer.h>

#include <atomic>
#include <new>

#include "boot_trial.h"
#include "config.h"
#include "fogger_ble.h"
#include "fw_version.h"
#include "mqtt_ha.h"
#include "ota.h"
#include "sequencer.h"
#include "timekeeper.h"
#include "web_server.h"
#include "wifi_mgr.h"

// Keep the Arduino core from confirming an updated firmware before it has run;
// confirmFirmware() does it instead (boot_trial.h).
extern "C" bool verifyRollbackLater() { return true; }

// Memory set aside for throwing exceptions. This SDK reserves none, and then a
// std::bad_alloc that can't be allocated either ends the program before any catch
// sees it, which is exactly when the handlers below are needed. The linker puts
// this in place of the SDK's own function (platformio.ini, --defsym).
extern "C" size_t wraithExceptionReserve() { return 1024; }

namespace {

fogger::Config g_config;
fogger::FoggerBle g_fogger;
fogger::WifiManager g_wifi;
fogger::OtaUpdater g_ota;
fogger::TimeKeeper g_time;
fogger::Sequencer g_seq;
fogger::WebServer g_web;
fogger::MqttHa g_mqtt;

String g_line;

// Stable per-device id from the eFuse MAC, e.g. "wraith-7b3c20". getEfuseMac()
// stores the six MAC octets low-byte-first, so the device's last three octets
// (what you see on the label / router) are bytes 3..5 -> shifts 24/32/40.
std::string makeDeviceId() {
  uint64_t mac = ESP.getEfuseMac();
  char buf[20];
  snprintf(buf, sizeof(buf), "wraith-%02x%02x%02x", (unsigned)((mac >> 24) & 0xFF),
           (unsigned)((mac >> 32) & 0xFF), (unsigned)((mac >> 40) & 0xFF));
  return std::string(buf);
}

// The firmware is built with C++ exceptions: an uncaught std::bad_alloc aborts
// the chip, and a controller reset mid-fog leaves the machine spraying for about
// a minute. Run a loop step so that running out of memory skips it instead.
constexpr uint32_t kLowMemoryLogMs = 1000;  // at most one warning a second

template <typename Step>
void guarded(const char* what, Step&& step) {
  try {
    step();
  } catch (const std::bad_alloc&) {
    static uint32_t lastLogMs = 0;
    if (millis() - lastLogMs >= kLowMemoryLogMs) {
      lastLogMs = millis();
      log_w("loop: out of memory in %s; step skipped (heap %u, largest block %u)", what,
            (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
    }
  }
}

// --- Watchdog -------------------------------------------------------------------
// loop() writes every STOP, so nothing may hold it for long. A timer on another
// task checks twice a second.
std::atomic<uint32_t> g_lastPassMs{0};
constexpr uint64_t kWatchdogPeriodUs = 500000;

void watchLoop(void* /*arg*/) {
  g_fogger.dropStuckLink();  // a BLE write that gets no answer
  if (fogger::loopIsStuck(millis(), g_lastPassMs.load())) {
    // Restart: the STOP on the next link is then the only way to end fog. Not
    // ESP.restart(), whose shutdown steps could wait for whatever holds loop().
    esp_system_abort("loop() is stuck");
  }
}

void startWatchdog() {
  g_lastPassMs.store(millis());
  esp_timer_create_args_t args = {};
  args.callback = &watchLoop;
  args.name = "watchdog";
  esp_timer_handle_t timer = nullptr;
  if (esp_timer_create(&args, &timer) != ESP_OK ||
      esp_timer_start_periodic(timer, kWatchdogPeriodUs) != ESP_OK) {
    Serial.println(F("WARN: could not start the watchdog"));
  }
}

// --- Updated firmware on trial (boot_trial.h) --------------------------------------
fogger::BootTrial g_trial;

bool runningImageIsUnconfirmed() {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
         state == ESP_OTA_IMG_PENDING_VERIFY;
}

void confirmFirmware(bool restarting) {
  const fogger::WifiMode mode = g_wifi.mode();
  const bool networkUp =
      mode == fogger::WifiMode::kStaConnected || mode == fogger::WifiMode::kApPortal;
  if (!g_trial.due(millis(), networkUp, restarting)) return;
  if (runningImageIsUnconfirmed() && esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
    log_e("update: could not confirm the running firmware; trying again");
    return;
  }
  g_trial.confirmed();
  g_ota.setOnTrial(false);
  // Only now does this build become the OTA anti-downgrade floor (never lowers).
  if (!g_config.bumpMinBuild(fogger::fwBuild())) {
    Serial.println(F("WARN: could not persist OTA floor; using running build"));
  }
  Serial.println(F("firmware confirmed"));
}

// Home Assistant shows whatever was published last, so keep it current even when
// no status frames arrive.
void publishMqttState() {
  constexpr uint32_t kPeriodMs = 1000;
  static uint32_t lastMs = 0;
  if (millis() - lastMs < kPeriodMs) return;
  lastMs = millis();
  g_mqtt.publishState(g_fogger.snapshot());
}

// Serial and MQTT power-off (the web route does the same through its deps).
// A running program ends first, so it can't fire again.
bool powerOffMachine() {
  if (!g_fogger.connected()) return false;  // nothing to switch off; no "powered off"
  if (g_seq.running()) g_seq.stop("powered off");
  return g_fogger.requestPowerOff();
}

void pollSerial() {
  while (Serial.available() > 0) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      g_line.trim();
      if (g_line == "stop" || g_line == "x") {
        // End any running program first (like the web/MQTT STOP), or its next
        // pulse would re-ignite fog after this STOP. stop() latches STOP under
        // the sequencer lock, so a racing program start can't outlive it.
        g_seq.stop();
        Serial.println(g_fogger.requestFogStop()
                           ? F("-> STOP queued")
                           : F("-> no link: STOP is sent when the machine reconnects; "
                               "use its own button now"));
      } else if (g_line == "status") {
        const auto s = g_fogger.snapshot();
        // Heap too: in setup mode the HTTP status isn't reachable from the LAN.
        Serial.printf("link=%s fog=%d batt=%u%% ip=%s heap=%u min=%u block=%u\n",
                      fogger::linkStateName(s.link), s.status.isFogging(),
                      s.status.batteryMin(), g_wifi.status().ip.c_str(),
                      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
                      (unsigned)ESP.getMaxAllocHeap());
      } else if (g_line == "poweroff") {
        Serial.println(powerOffMachine()
                           ? F("-> power-off queued; the machine switches off in a few seconds")
                           : F("-> rejected (not connected)"));
      } else if (g_line.length() > 0) {
        Serial.println(
            F("serial: 'stop'/'x', 'status' or 'poweroff' (full control is in the web UI)"));
      }
      g_line = "";
    } else if (g_line.length() < 32) {
      g_line += c;
    }
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  // Serial is the C3's native USB console. Never let a write wait for a host
  // that is plugged in but not reading: it would stall loop(), and with it STOP.
  Serial.setTxTimeoutMs(0);
#endif
  delay(200);
  Serial.println(F("\nWraith controller booting…"));

  if (!g_config.begin()) {
    Serial.println(F("WARN: config/NVS unavailable; using defaults"));
  }
  // OTA refuses anything older than the running build, or than the stored floor.
  // That floor is raised only once this firmware is confirmed (confirmFirmware()).
  // fwBuild() reads the embedded marker, which keeps it in the image.
  const uint32_t stored = g_config.get().minBuild;
  g_ota.setMinBuild(stored > fogger::fwBuild() ? stored : fogger::fwBuild());
  g_ota.setOnTrial(runningImageIsUnconfirmed());

  // BLE central. Empty target => discover-only until one is chosen in the UI.
  fogger::FoggerBleConfig bcfg;
  bcfg.targetMac = g_config.get().targetMac;
  g_fogger.setRunLimitMinutes(g_config.get().runLimitMinutes);
  if (!g_fogger.begin(bcfg)) {
    Serial.println(F("WARN: BLE init failed; the machine can't be reached"));
  }

  const fogger::ConfigData cfg = g_config.get();

  // Wi-Fi: saved STA creds, else the captive portal on an open setup network.
  // Open on purpose (onboarding needs nothing but a phone): over it the web
  // server allows only what setup_access.h lists (WebServer::guardRequest).
  fogger::WifiConfig wcfg;
  wcfg.ssid = cfg.wifiSsid;
  wcfg.pass = cfg.wifiPass;
  wcfg.apName = makeDeviceId();      // AP SSID stays unique/stable
  // mDNS hostname: use the configured name if set, else the auto device id.
  wcfg.hostname = cfg.hostname.empty() ? makeDeviceId() : cfg.hostname;
  // Persist STA creds only after they are proven to work (deferred to got-IP).
  g_wifi.onStaConnected(
      [](const std::string& ssid, const std::string& pass) {
        if (!g_config.setWifi(ssid, pass)) {
          Serial.println(F("WARN: could not store the Wi-Fi network; it is lost on restart"));
        }
      });
  g_wifi.begin(wcfg);
  Serial.printf("setup AP: SSID '%s' (open, Wi-Fi setup only)\n", wcfg.apName.c_str());

  // Wall-clock time via SNTP (syncs once the network is up).
  fogger::TimeConfig tcfg;
  tcfg.tz = cfg.timezone;
  tcfg.ntp1 = cfg.ntpServer;
  g_time.begin(tcfg);

  // Timed programs ("modes") drive the same BLE command path. Wire BEFORE the
  // web server starts, so an early request can't hit unwired callbacks.
  g_seq.wire([] { return g_fogger.requestFogStart(); },
             [] { return g_fogger.requestFogStop(); },
             [](uint32_t d) { return g_fogger.requestDensity(d); },
             [](uint8_t f) { return g_fogger.requestFan(f); },
             [] { return g_fogger.connected(); },
             [] {
               const fogger::FoggerSnapshot s = g_fogger.snapshot();
               return fogger::readOutput(s.connected, s.status.valid,
                                         s.status.outputActive != 0, s.lastStatusMs,
                                         millis());
             });

  // Web control surface.
  fogger::WebServerDeps deps;
  deps.fogger = &g_fogger;
  deps.wifi = &g_wifi;
  deps.config = &g_config;
  deps.ota = &g_ota;
  deps.time = &g_time;
  deps.seq = &g_seq;
  deps.mqtt = &g_mqtt;  // connection state for the UI
  g_web.begin(deps);

  // MQTT / Home Assistant (plain, TLS, or (secure) WebSocket per the settings).
  fogger::MqttHaConfig mcfg;
  mcfg.broker = cfg.mqtt;
  mcfg.deviceId = makeDeviceId();
  mcfg.time = &g_time;
  // MQTT fog commands also cancel any running program so it cannot re-fire.
  // These run on the MQTT task; the sequencer and BLE request API are
  // thread-safe.
  g_mqtt.onCommands(
      [] {
        if (g_ota.isActive()) {
          log_w("mqtt: fog START ignored: an update is in progress");
          return false;
        }
        g_seq.cancel();
        return g_fogger.requestFogStart();
      },
      // stop() (not cancel()): ends any program and latches STOP atomically
      // under the sequencer lock, so a web program start racing this MQTT OFF
      // (async task preempting the MQTT task) can't leave a program running.
      [] { g_seq.stop(); return g_fogger.requestFogStop(); },
      [](uint32_t d) { return g_fogger.requestDensity(d); },
      [](uint8_t f) { return g_fogger.requestFan(f); },
      [] { return powerOffMachine(); });
  g_mqtt.begin(mcfg);

  // New telemetry goes to open pages at once (from the loop thread).
  g_fogger.onStatus([](const fogger::FoggerSnapshot& snap) { g_web.pushStatus(snap); });

  Serial.printf("ready: id=%s build=%u (floor=%u%s)\n", makeDeviceId().c_str(),
                (unsigned)fogger::fwBuild(), (unsigned)g_config.get().minBuild,
                g_ota.onTrial() ? ", update on trial" : "");
  startWatchdog();
}

// Latch a STOP and pump the BLE loop briefly so the machine isn't left spraying
// when the link drops on restart (reboot / factory reset / OTA). With no link now,
// the STOP on the next connect does it.
void stopFogAndRestart() {
  constexpr int kFlushPasses = 20;  // ~400 ms to flush the STOP write
  constexpr uint32_t kFlushPassMs = 20;
  Serial.println(F("stopping fog, then rebooting…"));
  // The MQTT task and the web task keep running during the flush below, so
  // block any START they might latch before queueing the final STOP.
  g_fogger.inhibitStarts();
  g_seq.cancel();
  g_fogger.requestFogStop();
  for (int i = 0; i < kFlushPasses; ++i) {
    guarded("restart", [] { g_fogger.loop(); });
    delay(kFlushPassMs);
  }
  guarded("update", [] { confirmFirmware(/*restarting=*/true); });
  ESP.restart();
}

void loop() {
  g_lastPassMs.store(millis());  // see watchLoop()
  // MQTT runs only while Wi-Fi is on a network (its own task starts / stops it).
  g_mqtt.setNetworkUp(g_wifi.mode() == fogger::WifiMode::kStaConnected);
  // Each step is guarded on its own, so one that runs out of memory can't skip
  // the others (the BLE loop writes STOP; the sequencer ends pulses).
  guarded("ble", [] { g_fogger.loop(); });
  guarded("wifi", [] { g_wifi.loop(); });
  guarded("web", [] { g_web.loop(); });
  guarded("program", [] { g_seq.loop(); });  // (MQTT runs on its own task)
  guarded("serial", [] { pollSerial(); });
  guarded("mqtt", [] { publishMqttState(); });
  guarded("update", [] { confirmFirmware(/*restarting=*/false); });

  if (g_web.rebootPending()) stopFogAndRestart();
  delay(5);
}
