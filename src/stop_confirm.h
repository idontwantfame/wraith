// stop_confirm.h — makes sure a delivered STOP really ended the fog.
//
// The machine's radio is a Bluetooth-to-serial bridge: an acknowledged write
// proves that the bridge has the STOP, not that the machine acted on it. After
// each STOP, StopConfirm reads the machine's own output report and asks for
// another STOP while fresh frames still show fog.
//
// Pure logic (no Arduino), so it is host-tested (test/test_run_limit).
#pragma once

#include <stdint.h>

#include "program_watch.h"

namespace fogger {

// Output still on this long after a STOP means the machine missed it (it
// switches within about 0.65 s).
constexpr uint32_t kStopConfirmMs = 2000;

class StopConfirm {
 public:
  // Call when a STOP write was acknowledged.
  void delivered(uint32_t nowMs) {
    waiting_ = true;
    deliveredMs_ = nowMs;
    offs_.reset();
  }

  // Call when a START is about to be written: output is wanted again.
  void cancel() { waiting_ = false; }

  // Feed the newest telemetry. True when the STOP has to be sent again; the next
  // delivered() starts a new wait. Once the output reads off the wait is over, so
  // fog that someone starts at the machine later is left alone.
  bool observe(const OutputSample& sample) {
    if (!waiting_ || sample.reading == OutputReading::kUnknown) return false;
    const int32_t since = static_cast<int32_t>(sample.frameMs - deliveredMs_);
    if (since < static_cast<int32_t>(kPulseSettleMs)) return false;  // still switching
    if (offs_.observe(sample)) waiting_ = false;
    if (sample.reading != OutputReading::kOn || since < static_cast<int32_t>(kStopConfirmMs)) {
      return false;
    }
    waiting_ = false;
    return true;
  }

 private:
  bool waiting_ = false;
  uint32_t deliveredMs_ = 0;
  OffFrames offs_;
};

}  // namespace fogger
