// machine_sim.h — a model fog machine behind the stand-in NimBLE stack, so a
// suite can run the real src/fogger_ble.cpp and src/sequencer.cpp.
//
// What it models (docs/PROTOCOL.md): output switches about 0.5 s after a
// command, a status frame arrives every 0.2 s while the link is up, and the
// Bluetooth bridge acknowledges a write whether or not the machine acts on it.
#pragma once

#include <NimBLEDevice.h>

#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>

#include "Arduino.h"
#include "fogger_ble.h"
#include "sequencer.h"

namespace sim {

constexpr uint32_t kSecond = 1000;
constexpr uint32_t kMinute = 60 * kSecond;
constexpr uint32_t kTickMs = 5;
constexpr uint32_t kSwitchLagMs = 500;
constexpr uint32_t kFrameEveryMs = 200;
constexpr uint32_t kNimbleWriteTimeoutMs = 30000;  // the host stack gives up here
constexpr char kMachineA[] = "70:19:88:B1:22:50";
constexpr char kMachineB[] = "70:19:88:B1:22:51";

struct Machine {
  bool reachable = false;
  bool output = false;       // fog is really coming out
  bool wanted = false;       // what the last command asked for
  uint32_t switchAtMs = 0;
  uint32_t lastFrameMs = 0;
  bool sendsFrames = true;
  bool refusesStart = false;
  int dropStops = 0;         // STOPs the bridge acknowledges but the machine misses
  int dropStarts = 0;
  int glitchFrames = 0;      // next frames that read "off" although fog is on
  int starts = 0;
  int stops = 0;
  int powerOffs = 0;
};

// The radio and the clock, shared by the stand-in classes below.
struct World {
  std::map<std::string, Machine> machines;
  NimBLEScan scan;
  NimBLEClient client;
  NimBLERemoteService service;
  NimBLERemoteCharacteristic command, status;
  uint32_t writeMs = 15;
  int failWrites = 0;        // nothing reaches the machine, the write fails
  int loseAcks = 0;          // the machine acts, but the write reports failure
  bool bridgeHangs = false;  // writes get no answer at all
  std::function<void(const uint8_t*)> duringWrite;  // runs once, inside a write
  std::function<void()> otherTask;                  // runs every 0.5 s in a hung write
};
inline World g_world;

inline void press(Machine& m, bool on) {
  m.wanted = on;
  m.switchAtMs = g_nowMs + kSwitchLagMs;
}

inline void sendFrame(Machine& m) {
  const bool reads = m.output && m.glitchFrames == 0;
  if (m.glitchFrames > 0) --m.glitchFrames;
  uint8_t f[20] = {0xAA, 0x55, 0x14, 0, 0, 0, 0x61, 0xA8, 70, 100,
                   0,    0,    80,   80, 0, 0, uint8_t(reads ? 1 : 0), 0xFF, 0xFF, 0xFF};
  if (g_world.status.notify) g_world.status.notify(&g_world.status, f, sizeof(f), true);
}

inline void tickMachine(const std::string& mac, Machine& m) {
  if (m.output != m.wanted && int32_t(g_nowMs - m.switchAtMs) >= 0) m.output = m.wanted;
  const bool linked = g_world.client.up && g_world.client.peer == mac;
  if (linked && m.sendsFrames && g_nowMs - m.lastFrameMs >= kFrameEveryMs) {
    m.lastFrameMs = g_nowMs;
    sendFrame(m);
  }
}

inline void advance(uint32_t ms) {
  for (uint32_t i = 0; i < ms; i += kTickMs) {
    g_nowMs += kTickMs;
    for (auto& [mac, machine] : g_world.machines) tickMachine(mac, machine);
  }
}

inline void obey(Machine& m, const uint8_t* d, size_t len) {
  if (d[2] == 0x00) {
    ++m.starts;
    if (m.dropStarts > 0) --m.dropStarts;
    else if (!m.refusesStart) press(m, true);
  }
  if (d[2] == 0x02) {
    ++m.stops;
    if (m.dropStops > 0) --m.dropStops;
    else press(m, false);
  }
  if (len == 7 && d[5] == 0x03) ++m.powerOffs;
}

// No answer: the write returns when the link goes away or the stack gives up.
inline bool hungWrite() {
  for (uint32_t waited = 0; waited < kNimbleWriteTimeoutMs && g_world.client.up; waited += 500) {
    advance(500);
    if (g_world.otherTask) g_world.otherTask();
  }
  return false;
}

// The controller under test: the real BLE client and sequencer, wired as main.cpp does.
struct Controller {
  fogger::FoggerBle ble;
  fogger::Sequencer seq;

  explicit Controller(const std::string& target = kMachineA, uint16_t limitMinutes = 10) {
    using namespace fogger;
    seq.wire([this] { return ble.requestFogStart(); }, [this] { return ble.requestFogStop(); },
             [this](uint32_t d) { return ble.requestDensity(d); },
             [this](uint8_t f) { return ble.requestFan(f); }, [this] { return ble.connected(); },
             [this] {
               const FoggerSnapshot s = ble.snapshot();
               return readOutput(s.connected, s.status.valid, s.status.outputActive != 0,
                                 s.lastStatusMs, millis());
             });
    ble.setRunLimitMinutes(limitMinutes);
    FoggerBleConfig cfg;
    cfg.targetMac = target;
    ble.begin(cfg);
  }

  void step() {
    advance(kTickMs);
    for (auto& [mac, machine] : g_world.machines) {
      if (!g_world.scan.running || !machine.reachable) continue;
      NimBLEAdvertisedDevice device;
      device.mac = mac;
      g_world.scan.callbacks->onResult(&device);
    }
    ble.loop();
    seq.loop();
  }
  void run(uint32_t ms) {
    const uint32_t end = g_nowMs + ms;
    while (int32_t(end - g_nowMs) > 0) step();
  }

  // What the web page's (and MQTT's) START and STOP do.
  bool start() {
    seq.cancel();
    return ble.requestFogStart();
  }
  bool stop() {
    seq.stop();
    return ble.requestFogStop();
  }
  bool runProgram(uint32_t onMs, uint32_t offMs, uint16_t repeats) {
    fogger::FogProgram p;
    p.onMs = onMs;
    p.offMs = offMs;
    p.repeats = repeats;
    return seq.start(p);
  }
  std::string lastStop() const { return seq.status().lastStop; }
};

// A fresh world with machine A switched on and in range.
inline Machine& reset() {
  g_world = World{};
  g_world.machines[kMachineA].reachable = true;
  g_world.machines[kMachineB].reachable = false;
  return g_world.machines[kMachineA];
}
inline Machine& machineB() { return g_world.machines[kMachineB]; }

inline void dropLink(bool stillReachable) {
  g_world.machines[g_world.client.peer].reachable = stillReachable;
  g_world.client.disconnect();
}

}  // namespace sim

inline NimBLEScan* NimBLEDevice::getScan() { return &sim::g_world.scan; }
inline NimBLEClient* NimBLEDevice::createClient() { return &sim::g_world.client; }
inline NimBLERemoteService* NimBLEClient::getService(const char*) { return &sim::g_world.service; }
inline NimBLERemoteCharacteristic* NimBLERemoteService::getCharacteristic(const char* uuid) {
  return std::strstr(uuid, "fff1") ? &sim::g_world.status : &sim::g_world.command;
}

inline bool NimBLEClient::connect(const NimBLEAddress& address) {
  const auto it = sim::g_world.machines.find(address.value);
  if (it == sim::g_world.machines.end() || !it->second.reachable) {
    sim::advance(8000);  // the connect timeout
    return false;
  }
  sim::advance(300);
  up = true;
  peer = address.value;
  return true;
}

inline bool NimBLEClient::disconnect() {
  if (up) {
    up = false;
    if (callbacks) callbacks->onDisconnect(this, 0);
  }
  return true;
}

inline bool NimBLERemoteCharacteristic::writeValue(const uint8_t* data, size_t len, bool) {
  using sim::g_world;
  if (!g_world.client.up) return false;
  if (g_world.duringWrite) {
    const auto act = std::move(g_world.duringWrite);
    g_world.duringWrite = nullptr;
    act(data);
  }
  if (g_world.bridgeHangs) return sim::hungWrite();
  sim::advance(g_world.writeMs);
  if (g_world.failWrites > 0) {
    --g_world.failWrites;
    return false;
  }
  if (len >= 3) sim::obey(g_world.machines[g_world.client.peer], data, len);
  if (g_world.loseAcks > 0) {
    --g_world.loseAcks;
    return false;
  }
  return true;
}
