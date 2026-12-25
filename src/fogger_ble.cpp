// fogger_ble.cpp — the BLE link: scan, connect, discover, telemetry, teardown.
// The commands are in fogger_commands.cpp. See fogger_ble.h.
//
// API target: NimBLE-Arduino 2.x (required by Arduino-ESP32 3.x / IDF 5.x).
#include "fogger_ble.h"

#include <NimBLEDevice.h>

#include <algorithm>
#include <cctype>
#include <new>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace fogger {
namespace {

constexpr uint32_t kScanRestartMs = 12000;  // re-arm scan if nothing is found
constexpr uint32_t kRssiPollMs = 2000;      // live-link signal refresh while connected
constexpr bool kWriteWithResponse = true;   // protocol uses Write Request
// How long a GATT operation may hold loop() before dropStuckLink() ends the link.
// A healthy write takes well under 0.2 s.
constexpr uint32_t kWriteMaxMs = 2000;
constexpr uint32_t kSetupMaxMs = 10000;  // discovery and subscribing: many round trips

SemaphoreHandle_t asMutex(void* h) { return static_cast<SemaphoreHandle_t>(h); }

// Scoped FreeRTOS mutex. The firmware is built with exceptions and std::string
// copies made under these locks can throw bad_alloc; a lock released by hand
// would then stay held forever and wedge the BLE host task.
class MutexLock {
 public:
  explicit MutexLock(void* m)
      : m_(asMutex(m)),
        locked_(m_ != nullptr && xSemaphoreTake(m_, portMAX_DELAY) == pdTRUE) {}
  ~MutexLock() {
    if (locked_) xSemaphoreGive(m_);
  }
  bool locked() const { return locked_; }
  MutexLock(const MutexLock&) = delete;
  MutexLock& operator=(const MutexLock&) = delete;

 private:
  SemaphoreHandle_t m_;
  bool locked_;
};

// Marks a GATT operation as in progress, with the time by which it must be done.
class GattDeadline {
 public:
  GattDeadline(std::atomic<uint32_t>& deadline, uint32_t maxMs) : deadline_(deadline) {
    deadline_.store((millis() + maxMs) | 1);  // never 0 (= none)
  }
  ~GattDeadline() { deadline_.store(0); }
  GattDeadline(const GattDeadline&) = delete;
  GattDeadline& operator=(const GattDeadline&) = delete;

 private:
  std::atomic<uint32_t>& deadline_;
};

NimBLEClient* asClient(void* h) { return static_cast<NimBLEClient*>(h); }
NimBLERemoteCharacteristic* asChar(void* h) {
  return static_cast<NimBLERemoteCharacteristic*>(h);
}

std::string toLower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return s;
}

}  // namespace

const char* linkStateName(LinkState state) {
  switch (state) {
    case LinkState::kIdle: return "idle";
    case LinkState::kScanning: return "scanning";
    case LinkState::kConnecting: return "connecting";
    case LinkState::kConnected: return "connected";
  }
  return "unknown";
}

// --- NimBLE callback shims ---------------------------------------------------
// NimBLE invokes these on the host task. They do the minimum (match / flag) and
// hand off to the owning FoggerBle; all heavy work stays on the loop() thread.

class ScanShim : public NimBLEScanCallbacks {
 public:
  void setOwner(FoggerBle* owner) { owner_ = owner; }
  void onResult(const NimBLEAdvertisedDevice* dev) override {
    // A bad_alloc escaping into NimBLE would abort the chip; an advertisement
    // dropped under memory pressure is harmless (the next one comes shortly).
    try {
      const std::string name = dev->getName();
      // A fog machine advertises the FFF0 service and/or the CH9141 name.
      const bool looksLikeMachine =
          dev->isAdvertisingService(NimBLEUUID(kServiceUuid)) ||
          name.rfind("CH9141", 0) == 0;
      owner_->handleAdvertisement(dev->getAddress().toString(), name,
                                  looksLikeMachine, dev->getRSSI());
    } catch (const std::bad_alloc&) {
      log_w("ble: out of memory; advertisement skipped");  // the next one is soon
    }
  }

 private:
  FoggerBle* owner_ = nullptr;
};

class ClientShim : public NimBLEClientCallbacks {
 public:
  void setOwner(FoggerBle* owner) { owner_ = owner; }
  void onDisconnect(NimBLEClient* /*client*/, int /*reason*/) override {
    owner_->onBleDisconnect();  // just flag it; loop() does the teardown
  }

 private:
  FoggerBle* owner_ = nullptr;
};

// --- Lifecycle ---------------------------------------------------------------

bool FoggerBle::begin(const FoggerBleConfig& cfg) {
  if (started_) return true;
  cfg_ = cfg;
  targetMac_ = cfg_.targetMac;  // seed the live target from persisted config

  discoveredMux_ = xSemaphoreCreateMutex();
  targetMux_ = xSemaphoreCreateMutex();
  if (discoveredMux_ == nullptr || targetMux_ == nullptr) {
    log_e("fogger_ble: failed to create mutexes");
    return false;
  }

  if (!NimBLEDevice::init("")) {
    log_e("fogger_ble: NimBLE init failed");
    return false;  // BLE stays inert (loop() is a no-op until started_)
  }
  NimBLEScan* scan = NimBLEDevice::getScan();
  // Static shim: created once, lives for the process, never leaked.
  static ScanShim scanShim;
  scanShim.setOwner(this);
  scan->setScanCallbacks(&scanShim, /*wantDuplicates=*/false);
  scan->setActiveScan(true);
  // Callbacks only. By default the library keeps every device it ever hears, and
  // phones change their address every few minutes: memory would run out in time.
  scan->setMaxResults(0);
  // Duty-cycle the scan (~30%) so Wi-Fi gets radio time on the single-radio C3.
  // A full-duty continuous scan starves the softAP and blocks clients from
  // associating ("failed to join"). window < interval leaves gaps for Wi-Fi.
  scan->setInterval(100);
  scan->setWindow(30);

  started_ = true;
  link_.store(LinkState::kIdle);
  nextScanAtMs_ = millis();  // scan immediately on the first loop()
  log_i("fogger_ble: started, target=%s", targetMac_.c_str());
  return true;
}

void FoggerBle::loop() {
  if (!started_) return;
  // Apply any setTarget() from another task, on this task. Out of memory it waits for
  // the next pass, but the run limit and a STOP below must not wait with it.
  try {
    applyPendingTarget();
  } catch (const std::bad_alloc&) {
    log_w("fogger_ble: out of memory; changing the machine later");
  }
  // Run the teardown for an async drop here (single writer for loop-owned state).
  // Confirm the client really is down, so a stale callback (e.g. from a
  // deliberate disconnect) can't tear down a freshly re-established link.
  if (linkDropped_.exchange(false) && link_.load() != LinkState::kIdle &&
      (client_ == nullptr || !asClient(client_)->isConnected())) {
    handleDisconnect();
  }
  enforceRunLimit();  // whatever the link state: a STOP latched now goes out on reconnect
  const uint32_t now = millis();

  switch (link_.load()) {
    case LinkState::kIdle:
      if ((int32_t)(now - nextScanAtMs_) >= 0) startScan();  // wrap-safe
      break;
    case LinkState::kScanning:
      if (foundTarget_.load()) {
        try {
          connectToFound();
        } catch (const std::bad_alloc&) {
          // Out of memory mid-connect: drop any half-made link and rescan after
          // the backoff, rather than sit in kConnecting for good.
          log_w("fogger_ble: out of memory while connecting; will retry");
          if (client_ != nullptr && asClient(client_)->isConnected()) {
            asClient(client_)->disconnect();
          }
          handleDisconnect();
        }
      } else if (now - scanStartedMs_ > kScanRestartMs) {
        NimBLEDevice::getScan()->stop();
        startScan();  // recover from a silently-ended scan
      }
      break;
    case LinkState::kConnecting:
      break;  // connectToFound() resolves this synchronously
    case LinkState::kConnected:
      // The disconnect callback may not fire in every drop path; detect a dead
      // link here so we never sit "connected" on a stale handle.
      if (client_ == nullptr || !asClient(client_)->isConnected()) {
        handleDisconnect();
        break;
      }
      serviceCommands();
      pollLinkRssi(now);
      break;
  }

  // Publish newly-parsed frames from the loop thread (never from the BLE task).
  // The frame counter is read through snapshot(), i.e. under the telemetry lock.
  if (statusCb_) {
    const FoggerSnapshot snap = snapshot();
    if (snap.framesParsed != publishedFrames_) {
      publishedFrames_ = snap.framesParsed;
      statusCb_(snap);
    }
  }
}

// While connected, refresh the signal from the live link. The advertisement
// RSSI seen when connecting goes stale as soon as the link is up. This is a
// local query to the BLE controller (no radio traffic), so it doesn't delay
// commands.
void FoggerBle::pollLinkRssi(uint32_t now) {
  if ((int32_t)(now - nextRssiPollMs_) < 0) return;  // wrap-safe
  nextRssiPollMs_ = now + kRssiPollMs;
  const int rssi = asClient(client_)->getRssi();
  if (rssi == 0) return;  // query failed: keep the last value
  portENTER_CRITICAL(&mux_);
  rssi_ = rssi;
  portEXIT_CRITICAL(&mux_);
}

void FoggerBle::startScan() {
  link_.store(LinkState::kScanning);
  foundTarget_.store(false);
  scanStartedMs_ = millis();
  // duration 0 = scan until stopped (NimBLE 2.x: duration is in milliseconds).
  NimBLEDevice::getScan()->start(0, false);
  log_i("fogger_ble: scanning");
}

void FoggerBle::handleAdvertisement(const std::string& addr,
                                    const std::string& name,
                                    bool looksLikeMachine, int rssi) {
  if (looksLikeMachine) recordDiscovered(addr, name, rssi);

  // Match against the live target and record the connect address atomically, so
  // a target change on another task can't leave foundAddr_ pointing at the old
  // machine. Discover-only (never auto-connect) until a target is chosen.
  bool matched = false;
  {
    MutexLock lock(targetMux_);
    if (lock.locked() && !targetMac_.empty() && toLower(addr) == toLower(targetMac_)) {
      foundAddr_ = addr;
      matched = true;
    }
  }
  if (!matched) return;

  foundTarget_.store(true);
  portENTER_CRITICAL(&mux_);
  rssi_ = rssi;
  portEXIT_CRITICAL(&mux_);
  NimBLEDevice::getScan()->stop();  // must be stopped before connecting
}

void FoggerBle::recordDiscovered(const std::string& mac, const std::string& rawName,
                                 int rssi) {
  constexpr size_t kMaxDiscovered = 16;
  constexpr size_t kMaxNameLen = 32;
  // Advertised names are attacker-controlled; bound the length we store.
  const std::string name =
      rawName.size() > kMaxNameLen ? rawName.substr(0, kMaxNameLen) : rawName;
  const std::string macLower = toLower(mac);
  const std::string target = toLower(targetMac());  // taken before discoveredMux_
  const uint32_t now = millis();
  bool added = false;
  {
    MutexLock lock(discoveredMux_);
    if (!lock.locked()) return;
    bool found = false;
    for (auto& d : discovered_) {
      if (toLower(d.mac) == macLower) {
        d.rssi = rssi;
        d.lastSeenMs = now;
        if (!name.empty()) d.name = name;
        found = true;
        break;
      }
    }
    if (!found && discovered_.size() < kMaxDiscovered) {
      discovered_.push_back({mac, name, rssi, now});
      added = true;
    } else if (!found) {
      // Full (e.g. flooded with spoofed CH9141 adverts): replace the stalest
      // entry, never the bound target, so a real machine can still reach the
      // picker.
      auto victim = discovered_.end();
      for (auto it = discovered_.begin(); it != discovered_.end(); ++it) {
        if (toLower(it->mac) == target) continue;
        if (victim == discovered_.end() ||
            (int32_t)(it->lastSeenMs - victim->lastSeenMs) < 0) {
          victim = it;
        }
      }
      if (victim != discovered_.end()) {
        *victim = {mac, name, rssi, now};
        added = true;
      }
    }
  }
  if (added) {
    log_i("fogger_ble: discovered machine %s '%s' (%ddBm)", mac.c_str(),
          name.c_str(), rssi);
  }
}

std::vector<DiscoveredMachine> FoggerBle::discoveredMachines() const {
  MutexLock lock(discoveredMux_);
  if (!lock.locked()) return {};
  return discovered_;
}

std::string FoggerBle::targetMac() const {
  MutexLock lock(targetMux_);
  return lock.locked() ? targetMac_ : std::string();
}

TargetResult FoggerBle::setTarget(const std::string& mac, bool abandonStop) {
  // The machine we are bound to may be fogging with nothing but this STOP to end
  // it, so don't leave it unless told to. Re-selecting it is always fine.
  if (!abandonStop && !connected() && stopPending() && toLower(mac) != toLower(targetMac())) {
    return TargetResult::kStopPending;
  }
  // Marshal the change onto loop(); don't touch NimBLE/link state off-task.
  MutexLock lock(targetMux_);
  if (!lock.locked()) return TargetResult::kUnavailable;
  pendingTarget_ = mac;
  abandonStop_ = abandonStop;
  hasPendingTarget_ = true;
  return TargetResult::kAccepted;
}

void FoggerBle::applyPendingTarget() {
  std::string mac, previous;
  bool abandonStop = false;
  {
    MutexLock lock(targetMux_);
    if (!lock.locked() || !hasPendingTarget_) return;
    mac = pendingTarget_;
    previous = targetMac_;
    abandonStop = abandonStop_;
  }
  const bool same = toLower(mac) == toLower(previous);
  // Not ready: the request stays pending and is tried again on the next pass.
  if (!same && !readyToSwitch(abandonStop)) return;
  {
    MutexLock lock(targetMux_);
    if (!lock.locked() || pendingTarget_ != mac) return;  // replaced meanwhile: next pass
    targetMac_ = mac;  // if this throws, the request stays pending
    hasPendingTarget_ = false;
  }
  if (!same) {
    applyTarget(mac);
  } else if (link_.load() == LinkState::kIdle) {
    nextScanAtMs_ = millis();  // selected again while out of reach: look for it now
  }
}

// The machine we are about to leave must have its STOP first. With the link up,
// write it now; a write that keeps failing ends in a link drop, and then the STOP
// is owed to that machine until it is back (or the caller gives it up).
bool FoggerBle::readyToSwitch(bool abandonStop) {
  if (link_.load() == LinkState::kConnected) return stopBeforeDrop() || abandonStop;
  return abandonStop || !stopPending();
}

void FoggerBle::applyTarget(const std::string& mac) {
  // The old machine has its STOP, or the caller gave it up: nothing of it may
  // reach the new one, which gets its own STOP on connect.
  foundTarget_.store(false);
  runIntent_.store(RunIntent::kNone);
  fogStopOwed_.store(false);
  fogCommanded_.store(false);
  runLimit_.end();
  dropAdjustIntents();
  // Forget a stale matched address so a late advertisement can't reconnect the
  // old machine (reassembler is reset by handleDisconnect / connectToFound).
  {
    MutexLock lock(targetMux_);
    if (lock.locked()) foundAddr_.clear();
  }
  if (link_.load() == LinkState::kConnected && client_ != nullptr) {
    // Frames of the last ~0.5 s of fog may still arrive before the link is down.
    stoppedForDrop_ = true;
    asClient(client_)->disconnect();  // ClientShim -> flag -> loop -> rescan
  } else {
    NimBLEDevice::getScan()->stop();
    link_.store(LinkState::kIdle);
    nextScanAtMs_ = millis();  // rescan immediately with the new target
  }
  log_i("fogger_ble: target set to '%s'", mac.c_str());
}

void FoggerBle::connectToFound() {
  link_.store(LinkState::kConnecting);
  foundTarget_.store(false);
  resetReassembler_.store(true);  // notify task resets before it next feeds
  NimBLEDevice::getScan()->stop();

  if (client_ == nullptr) {
    client_ = NimBLEDevice::createClient();
    // Static shim: created once, lives for the process, never leaked.
    static ClientShim clientShim;
    clientShim.setOwner(this);
    asClient(client_)->setClientCallbacks(&clientShim, /*deleteCB=*/false);
    // Bound the blocking connect() so loop() (and a pending STOP) can't stall on
    // the ~30 s NimBLE default when a machine is powered off mid-connect.
    asClient(client_)->setConnectTimeout(8000);
  }

  std::string connectAddr, target;
  {
    MutexLock lock(targetMux_);
    if (lock.locked()) {
      connectAddr = foundAddr_;
      target = targetMac_;
    }
  }
  // The matched address must still be the current target (it can change between
  // the scan match and here); otherwise rescan for the new one.
  if (connectAddr.empty() || toLower(connectAddr) != toLower(target)) {
    link_.store(LinkState::kIdle);
    nextScanAtMs_ = millis();  // rescan immediately
    return;
  }

  NimBLEAddress addr(connectAddr, BLE_ADDR_PUBLIC);
  if (!asClient(client_)->connect(addr)) {
    log_w("fogger_ble: connect to %s failed", connectAddr.c_str());
    handleDisconnect();
    return;
  }

  bool usable = false;
  {
    const GattDeadline deadline(gattDeadlineMs_, kSetupMaxMs);
    usable = discoverCharacteristics();
  }
  if (!usable) {
    log_w("fogger_ble: service/characteristics not found; dropping link");
    asClient(client_)->disconnect();
    handleDisconnect();
    return;
  }

  // The link may have dropped during discovery: only publish "connected" if the
  // client is still up. The CAS keeps the kConnecting->kConnected transition
  // atomic with other paths; a drop during setup is caught here (isConnected)
  // and by the linkDropped_ flag on the next loop.
  LinkState expected = LinkState::kConnecting;
  const bool up = asClient(client_)->isConnected();
  if (up) goLive();
  if (!up || !link_.compare_exchange_strong(expected, LinkState::kConnected)) {
    log_w("fogger_ble: link dropped during setup; rescanning");
    asClient(client_)->disconnect();
    handleDisconnect();
    return;
  }
  log_i("fogger_ble: connected to %s", connectAddr.c_str());
}

// Every link starts with a STOP, whatever we know: fog may be left over from
// before a restart of this controller, or from a drop we saw too late, and nobody
// would be timing it. That also replaces any START latched for an earlier link.
// Called just before the link is published, so no request can come in between.
void FoggerBle::goLive() {
  stoppedForDrop_ = false;
  dropAdjustIntents();
  runIntent_.store(RunIntent::kStop);
}

bool FoggerBle::discoverCharacteristics() {
  NimBLERemoteService* svc = asClient(client_)->getService(kServiceUuid);
  if (svc == nullptr) return false;

  statusChar_ = svc->getCharacteristic(kStatusCharUuid);
  cmdChar_ = svc->getCharacteristic(kCommandCharUuid);
  if (statusChar_ == nullptr || cmdChar_ == nullptr) return false;

  if (!asChar(statusChar_)->canNotify()) return false;
  const bool ok = asChar(statusChar_)
                      ->subscribe(
                          /*notifications=*/true,
                          [this](NimBLERemoteCharacteristic*, uint8_t* data,
                                 size_t len, bool) { handleNotification(data, len); },
                          /*response=*/true);
  return ok;
}

void FoggerBle::handleDisconnect() {
  link_.store(LinkState::kIdle);  // first: from here on frames are ignored
  portENTER_CRITICAL(&mux_);
  const bool wasFogging = lastStatus_.isFogging();  // read before invalidating
  lastStatus_.valid = false;
  lastStatusMs_ = 0;
  portEXIT_CRITICAL(&mux_);
  cmdChar_ = nullptr;
  statusChar_ = nullptr;
  foundTarget_.store(false);
  resetReassembler_.store(true);  // notify task discards any half-frame
  nextScanAtMs_ = millis() + cfg_.reconnectBackoffMs;
  // Stale ignite/adjust/power-off intents must not fire after reconnect; a STOP
  // is kept so it is delivered the moment the link comes back.
  swapIntent(RunIntent::kStart, RunIntent::kNone);
  dropAdjustIntents();
  // The machine may keep spraying with no link (the protocol never guarantees a
  // stop on link loss) and nothing can stop it meanwhile. If it was fogging, or a
  // START was written that no frame has shown yet, latch a STOP so it is written
  // the moment the link is back: a run is never resumed blindly after an
  // unexpected drop (programs already do this). Not after our own drop, which
  // comes right behind a STOP.
  if (!stoppedForDrop_ && (wasFogging || fogCommanded_.load())) {
    runIntent_.store(RunIntent::kStop);
    fogStopOwed_.store(true);
    log_w("fogger_ble: link lost while fogging; STOP latched for reconnect");
  }
  stoppedForDrop_ = false;
  log_w("fogger_ble: disconnected; rescanning in %ums", cfg_.reconnectBackoffMs);
}

// --- Telemetry ---------------------------------------------------------------

void FoggerBle::handleNotification(const uint8_t* data, size_t len) {
  // Consume a reset requested by loop() here, so this task is the reassembler's
  // only writer (no cross-task race on its buffer).
  if (resetReassembler_.exchange(false)) reassembler_.reset();
  // Reassemble complete 20-byte frames; update shared state per valid frame.
  reassembler_.feed(data, len, [this](const StatusFrame& frame) {
    portENTER_CRITICAL(&mux_);
    // A machine we have just left can still send a few: they say nothing about the
    // next one.
    const LinkState link = link_.load();
    if (link == LinkState::kConnecting || link == LinkState::kConnected) {
      lastStatus_ = frame;
      lastStatusMs_ = millis();
      ++framesParsed_;
    }
    portEXIT_CRITICAL(&mux_);
  });
}

FoggerSnapshot FoggerBle::snapshot() const {
  FoggerSnapshot snap;
  portENTER_CRITICAL(&mux_);
  snap.rssi = rssi_;
  snap.lastStatusMs = lastStatusMs_;
  snap.framesParsed = framesParsed_;
  snap.status = lastStatus_;
  portEXIT_CRITICAL(&mux_);

  snap.runRemainingMs = runRemainingMs_.load();
  snap.link = link_.load();
  snap.connected = (snap.link == LinkState::kConnected);
  // Treat long-silent telemetry as not current (link may be up but mute).
  if (snap.lastStatusMs != 0 && millis() - snap.lastStatusMs > cfg_.staleStatusMs) {
    snap.status.valid = false;
  }
  return snap;
}

// --- GATT writes ---------------------------------------------------------------

bool FoggerBle::writeFrame(const uint8_t* buf, size_t len) {
  if (cmdChar_ == nullptr || link_.load() != LinkState::kConnected) return false;
  const GattDeadline deadline(gattDeadlineMs_, kWriteMaxMs);
  return asChar(cmdChar_)->writeValue(buf, len, kWriteWithResponse);
}

void FoggerBle::dropStuckLink() {
  uint32_t deadline = gattDeadlineMs_.load();
  if (deadline == 0 || (int32_t)(millis() - deadline) < 0) return;
  // One disconnect per operation, and none for an operation that has just ended.
  if (!gattDeadlineMs_.compare_exchange_strong(deadline, 0)) return;
  log_w("fogger_ble: the machine's radio stopped answering; dropping the link");
  // Ends the blocked call on loop(), which tears the link down and reconnects.
  // client_ was set before the first deadline was, and never changes.
  asClient(client_)->disconnect();
}

}  // namespace fogger
