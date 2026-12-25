// run_limit.h — ends a fog run that nobody stopped.
//
// A manual or MQTT start runs until someone sends STOP. If the phone, the Wi-Fi
// or the broker goes away meanwhile, nobody can. RunLimit times continuous fog
// from the START that Wraith wrote; the BLE layer sends a STOP when the limit
// set in Settings is reached.
//
// The clock is reset only by a delivered STOP, or by the machine's own report
// that output ended or never came on (the PulseWatch rules). Starting again
// while fog runs doesn't extend it, and missing telemetry doesn't reset it. A
// START sent after the limit's STOP is a new run with its own full time.
//
// Pure logic (no Arduino), so it is host-tested (test/test_run_limit).
#pragma once

#include <stdint.h>

#include "program_watch.h"

namespace fogger {

// There is deliberately no "unlimited". The top matches the program runtime cap.
constexpr uint16_t kRunLimitMinMinutes = 1;
constexpr uint16_t kRunLimitMaxMinutes = 120;
constexpr uint16_t kRunLimitDefaultMinutes = 10;

inline bool isValidRunLimitMinutes(int64_t minutes) {
  return minutes >= kRunLimitMinMinutes && minutes <= kRunLimitMaxMinutes;
}

// A stored value outside the range (damaged, or never set) means the default.
inline uint16_t runLimitOrDefault(uint16_t minutes) {
  return isValidRunLimitMinutes(minutes) ? minutes : kRunLimitDefaultMinutes;
}

inline uint32_t runLimitMs(uint16_t minutes) { return minutes * 60000UL; }

class RunLimit {
 public:
  // Call just before a START is written: the machine may act on one whose
  // acknowledgement is lost. Keeps the clock of a run that is already going.
  void start(uint32_t nowMs) {
    if (running_) return;
    running_ = true;
    startMs_ = nowMs;
    watch_.begin(nowMs);
  }

  // Call when the START write was acknowledged. The write can block for seconds,
  // so telemetry is judged from here; the run still counts from start().
  void startDelivered(uint32_t nowMs) {
    if (running_) watch_.begin(nowMs);
  }

  // Call when a STOP has been delivered.
  void end() {
    running_ = false;
    watch_.end();
  }

  // Feed the newest telemetry. True when the machine has just ended or refused
  // the run itself: it is no longer timed, so the caller must make sure with a
  // STOP that it stays off.
  bool observe(const OutputSample& sample) {
    if (!running_ || watch_.observe(sample) == PulseVerdict::kContinue) return false;
    end();
    return true;
  }

  // Stays true until end(), i.e. until a STOP has been delivered: a START that
  // replaces an unsent STOP must not buy the run more time.
  bool expired(uint32_t nowMs, uint32_t limitMs) const {
    return running_ && nowMs - startMs_ >= limitMs;  // wrap-safe
  }

  // Time left in the current run; 0 when none is going or it has expired.
  uint32_t remainingMs(uint32_t nowMs, uint32_t limitMs) const {
    if (!running_ || expired(nowMs, limitMs)) return 0;
    return limitMs - (nowMs - startMs_);
  }

 private:
  bool running_ = false;
  uint32_t startMs_ = 0;
  PulseWatch watch_;
};

}  // namespace fogger
