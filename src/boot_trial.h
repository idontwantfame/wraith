// boot_trial.h — when freshly updated firmware counts as working.
//
// After an update the bootloader keeps the previous firmware and returns to it if
// the new one restarts before it has been confirmed. The Arduino core would
// confirm it right at start-up, before anything has run. Wraith confirms it once
// loop() has run for a minute with Wi-Fi (or the setup network) up, which is what
// the next update needs. A deliberate restart from the page confirms it too: the
// page works, and nobody expects a saved setting to bring the old firmware back.
//
// A saved network that is out of reach therefore keeps the trial open (after an
// update the setup network doesn't open, wifi_mgr.cpp), and the next restart brings
// the previous firmware back. That is meant: from here, a network that is down looks
// the same as new firmware that can't join it any more, and the latter could only be
// repaired over USB.
//
// The anti-downgrade floor is raised only then as well; otherwise a new version
// that never got that far would block the way back.
//
// Pure logic (no Arduino), so it is host-tested (test/test_boot_trial).
#pragma once

#include <stdint.h>

namespace fogger {

constexpr uint32_t kTrialMs = 60000;

class BootTrial {
 public:
  bool passed() const { return passed_; }

  // Call from loop(). True when it is time to confirm; call confirmed() once that
  // has worked, else it is asked for again.
  bool due(uint32_t uptimeMs, bool networkUp, bool restarting) const {
    if (passed_ || !networkUp) return false;
    return restarting || uptimeMs >= kTrialMs;
  }
  void confirmed() { passed_ = true; }

 private:
  bool passed_ = false;
};

// When loop() counts as stuck. Its longest legitimate waits are a connect attempt
// (8 s) plus BLE discovery (10 s, fogger_ble.cpp), so this leaves a wide margin.
constexpr uint32_t kLoopStuckMs = 45000;

inline bool loopIsStuck(uint32_t nowMs, uint32_t lastPassMs) {
  // Signed: the pass may have been stamped a moment after `nowMs` was read.
  return static_cast<int32_t>(nowMs - lastPassMs) >= static_cast<int32_t>(kLoopStuckMs);
}

}  // namespace fogger
