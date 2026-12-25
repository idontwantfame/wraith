// fogger_commands.cpp — commands to the machine and the rules that end fog.
// The other half of FoggerBle (the link itself) is fogger_ble.cpp.
//
// Requests only latch an intent, from any task; the GATT write happens in
// serviceCommands() on loop(). START and STOP are mutually exclusive (the later
// wins). Density and fan keep only the latest value. A latched STOP is still
// delivered once the link is (re)established.
#include "fogger_ble.h"

namespace fogger {
namespace {

constexpr size_t kMaxCmdBytes = 8;           // longest writes: density and power-off (7)
constexpr uint32_t kStartWriteTtlMs = 3000;  // drop a START that can't be written in time
constexpr int kStopBeforeDropAttempts = 2;   // STOP writes tried per pass before a retarget
// The machine switched off ~7 s after the remote's power-off in the captures.
constexpr uint32_t kPowerOffWriteTtlMs = 3000;  // drop a power-off that can't be written in time
constexpr uint32_t kPowerOffHoldMs = 15000;     // refuse START/adjust this long after one

}  // namespace

// --- Requests (any task) -------------------------------------------------------

bool FoggerBle::requestFogStart() {
  // Only latch START while connected, so a request made while the link is down
  // is NOT delivered on a later connect (no unattended ignition). Never while
  // shutting down (reboot / OTA / factory reset flush a STOP first), nor while
  // the machine is switching off.
  if (!connected() || startsInhibited_.load() || powerOffHeld()) return false;
  runIntentAtMs_.store(millis());
  runIntent_.store(RunIntent::kStart);
  // The link may have dropped (and been torn down) since the check above, with a
  // STOP latched that this START has just replaced: put a STOP back.
  if (!connected()) {
    swapIntent(RunIntent::kStart, RunIntent::kStop);
    return false;
  }
  return true;
}

bool FoggerBle::requestFogStop() {
  // STOP always latches (retried / delivered on reconnect) — safety.
  runIntent_.store(RunIntent::kStop);
  return connected();
}

bool FoggerBle::requestDensity(uint32_t density) {
  if (!connected() || startsInhibited_.load() || powerOffHeld()) return false;
  densVal_.store(density);
  densReq_.store(true);
  return true;
}

bool FoggerBle::requestFan(uint8_t fan) {
  if (!connected() || startsInhibited_.load() || powerOffHeld()) return false;
  fanVal_.store(static_cast<uint32_t>(fan));
  fanReq_.store(true);
  return true;
}

bool FoggerBle::requestPowerOff() {
  // Connect-gated like START: latched across a drop, it would switch the
  // machine off again the next time someone powers it on.
  if (!connected()) return false;
  const uint32_t now = millis();
  powerOffAtMs_.store(now);
  powerOffHoldUntilMs_.store((now + kPowerOffHoldMs) | 1);  // never 0 (= no hold)
  runIntent_.store(RunIntent::kStop);  // fog still ends if the power-off write never lands
  powerOffReq_.store(true);
  // The link may have dropped (and been torn down) since the check above: don't
  // leave a power-off waiting for the next connection. The STOP may stay.
  if (!connected()) {
    clearPowerOff();
    return false;
  }
  return true;
}

bool FoggerBle::stopPending() const {
  if (stopOwed()) return true;
  return !connected() && runIntent_.load() == RunIntent::kStop && !targetMac().empty();
}

void FoggerBle::inhibitStarts() {
  startsInhibited_.store(true);
  // A START latched just before this must not be written either: turn it into a
  // STOP (serviceCommands() also re-checks, closing the store-vs-check race).
  swapIntent(RunIntent::kStart, RunIntent::kStop);
}

bool FoggerBle::powerOffHeld() const {
  // Signed, so a deadline stamped by another task a moment after our millis()
  // still reads as held. serviceCommands() clears it once expired, before the
  // signed difference could wrap back to positive.
  const uint32_t until = powerOffHoldUntilMs_.load();
  return until != 0 && (int32_t)(until - millis()) > 0;
}

void FoggerBle::clearPowerOff() {
  powerOffReq_.store(false);
  powerOffHoldUntilMs_.store(0);
}

void FoggerBle::dropAdjustIntents() {
  densReq_.store(false);
  fanReq_.store(false);
  clearPowerOff();
}

// --- Rules that end fog (loop only) ----------------------------------------------

// Stop fog that has run for as long as Settings allows, and repeat a STOP that
// the machine did not act on.
void FoggerBle::enforceRunLimit() {
  const FoggerSnapshot snap = snapshot();
  const uint32_t now = millis();
  const uint32_t limitMs = runLimitMs_.load();
  const OutputSample sample = readOutput(snap.connected, snap.status.valid,
                                         snap.status.outputActive != 0, snap.lastStatusMs, now);
  if (runLimit_.observe(sample)) {
    // The machine ended or refused the run. Send a STOP too, as a program does, so
    // it can't come back on untimed; but never over a newer START.
    swapIntent(RunIntent::kNone, RunIntent::kStop);
  }
  if (stopConfirm_.observe(sample)) {
    log_w("fogger_ble: the machine still reports fog after a STOP; sending it again");
    swapIntent(RunIntent::kNone, RunIntent::kStop);
  }
  const bool expired = runLimit_.expired(now, limitMs);
  if (expired) {
    // Latched again on every pass until a STOP is delivered (onStopDelivered), so
    // a START that replaced an unsent one is itself followed by a STOP.
    requestFogStop();
    if (!runExpired_) {
      log_w("fogger_ble: fog ran for %u min, the limit; stopping", (unsigned)(limitMs / 60000));
    }
  }
  runExpired_ = expired;
  runRemainingMs_.store(runLimit_.remainingMs(now, limitMs));
}

bool FoggerBle::stopBeforeDrop() {
  // The protocol gives no guarantee that the machine stops on link loss
  // (docs/PROTOCOL.md), so never abandon a live link mid-fog: write
  // an explicit STOP first. Harmless if the machine is already idle.
  uint8_t buf[kMaxCmdBytes];
  const size_t len = buildFogStop(buf);
  for (int attempt = 0; attempt < kStopBeforeDropAttempts; ++attempt) {
    if (writeFrame(buf, len)) {
      onStopDelivered();
      return true;
    }
  }
  runIntent_.store(RunIntent::kStop);  // still wanted: serviceCommands() tries too
  return false;
}

// The machine's radio has its STOP: forget the latched one (CAS, so a START that
// arrived during the write isn't lost), the one owed since a link drop, and the
// run clock. stopConfirm_ checks that the machine acted on it.
void FoggerBle::onStopDelivered() {
  swapIntent(RunIntent::kStop, RunIntent::kNone);
  fogStopOwed_.store(false);
  fogCommanded_.store(false);
  runLimit_.end();
  stopConfirm_.delivered(millis());
}

// --- Writing the latched intents (loop only) ---------------------------------------

void FoggerBle::serviceCommands() {
  if (cmdChar_ == nullptr) return;
  if (startsInhibited_.load()) {  // shutting down: a racing START becomes a STOP
    swapIntent(RunIntent::kStart, RunIntent::kStop);
  }
  if (!servicePowerOff()) return;

  // While a power-off is held, this loop is the final arbiter: a START, density
  // or fan that slipped past the request-side check (racing requestPowerOff on
  // another task) is never written. The START becomes a STOP rather than being
  // dropped, since it may have overwritten the STOP latched with the power-off.
  const bool held = powerOffHeld();
  if (held) {
    swapIntent(RunIntent::kStart, RunIntent::kStop);
  } else {
    // Clear an expired hold (CAS on the expired value, so a newer request isn't
    // lost); left set, the signed check would read held again ~24.9 days later.
    uint32_t until = powerOffHoldUntilMs_.load();
    if (until != 0 && (int32_t)(until - millis()) <= 0) {
      powerOffHoldUntilMs_.compare_exchange_strong(until, 0);
    }
  }

  // Apply only the intent read here: a STOP that arrives during the writes below
  // must win, and a START that does waits for the next pass.
  const RunIntent intent = runIntent_.load();
  if (intent == RunIntent::kStop && !serviceStop()) return;
  if (!serviceAdjust(held)) return;
  if (intent == RunIntent::kStart && runIntent_.load() == RunIntent::kStart) serviceStart();
}

// Power-off goes first: its write carries the STOP. Like START it is dropped if
// it can't be written in time. If its write fails, the STOP latched with it is
// still tried in the same pass.
bool FoggerBle::servicePowerOff() {
  if (!powerOffReq_.load()) return true;
  if ((int32_t)(millis() - powerOffAtMs_.load()) > (int32_t)kPowerOffWriteTtlMs) {
    clearPowerOff();
    log_w("fogger_ble: power-off not written in time; dropped (STOP still latched)");
    return true;
  }
  uint8_t buf[kMaxCmdBytes];
  if (!writeFrame(buf, buildPowerOff(buf))) return true;
  powerOffReq_.store(false);  // the hold stays until the link drops
  onStopDelivered();
  log_i("fogger_ble: power-off sent; the machine switches off in a few seconds");
  return false;
}

// STOP has priority and is retried: if its write fails, nothing else goes this pass.
bool FoggerBle::serviceStop() {
  uint8_t buf[kMaxCmdBytes];
  if (!writeFrame(buf, buildFogStop(buf))) return false;
  onStopDelivered();
  return true;
}

// Density/fan: clear the latch BEFORE the write (exchange), and re-latch only on
// failure, so a newer value set during the write is not dropped. Dropped while a
// power-off is held.
bool FoggerBle::serviceAdjust(bool held) {
  uint8_t buf[kMaxCmdBytes];
  if (densReq_.exchange(false) && !held) {
    if (!writeFrame(buf, buildDensity(buf, densVal_.load()))) {
      densReq_.store(true);
      return false;
    }
  }
  if (fanReq_.exchange(false) && !held) {
    if (!writeFrame(buf, buildFan(buf, static_cast<uint8_t>(fanVal_.load())))) {
      fanReq_.store(true);
      return false;
    }
  }
  return true;
}

// START goes last, so it uses the latest density/fan.
void FoggerBle::serviceStart() {
  if (powerOffHeld()) {
    // A power-off arrived during this pass: never ignite; keep its STOP.
    swapIntent(RunIntent::kStart, RunIntent::kStop);
    return;
  }
  if ((int32_t)(millis() - runIntentAtMs_.load()) > (int32_t)kStartWriteTtlMs) {
    // Too stale (writes kept failing): drop it rather than ignite late.
    swapIntent(RunIntent::kStart, RunIntent::kNone);
    return;
  }
  // Before the write: the machine may act on a START whose acknowledgement is lost.
  fogCommanded_.store(true);
  stoppedForDrop_ = false;
  stopConfirm_.cancel();
  runLimit_.start(millis());
  uint8_t buf[kMaxCmdBytes];
  if (writeFrame(buf, buildFogStart(buf))) {
    runLimit_.startDelivered(millis());
    swapIntent(RunIntent::kStart, RunIntent::kNone);
  }
}

}  // namespace fogger
