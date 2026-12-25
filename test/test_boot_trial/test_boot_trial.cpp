// test_boot_trial.cpp — when an updated firmware is confirmed, and when loop()
// counts as stuck (src/boot_trial.h).
#include "boot_trial.h"
#include "check.h"

namespace {

using fogger::BootTrial;
using fogger::kLoopStuckMs;
using fogger::kTrialMs;

void testConfirmedAfterAMinuteWithNetwork() {
  const BootTrial t;
  CHECK(!t.due(0, true, false));
  CHECK(!t.due(kTrialMs - 1, true, false));
  CHECK(t.due(kTrialMs, true, false));
}

void testNeverWithoutNetwork() {
  // Without Wi-Fi or the setup network there is no way to send the next update.
  const BootTrial t;
  CHECK(!t.due(kTrialMs * 100, false, false));
  CHECK(!t.due(kTrialMs * 100, false, true));
}

void testDeliberateRestartConfirmsEarly() {
  const BootTrial t;
  CHECK(t.due(5000, true, true));
}

void testAskedForUntilItWorked() {
  BootTrial t;
  CHECK(t.due(kTrialMs, true, false));
  CHECK(t.due(kTrialMs + 5, true, false));  // the first attempt failed
  t.confirmed();
  CHECK(t.passed());
  CHECK(!t.due(kTrialMs + 10, true, false));
  CHECK(!t.due(kTrialMs + 10, true, true));
}

void testStuckLoop() {
  CHECK(!fogger::loopIsStuck(1000, 1000));
  CHECK(!fogger::loopIsStuck(1000 + kLoopStuckMs - 1, 1000));
  CHECK(fogger::loopIsStuck(1000 + kLoopStuckMs, 1000));
  // A pass stamped just after the timer read the clock is not "49 days ago".
  CHECK(!fogger::loopIsStuck(1000, 1001));
  // Across the 32-bit wrap of millis().
  CHECK(!fogger::loopIsStuck(100, 0xFFFFFF00u));
  CHECK(fogger::loopIsStuck(kLoopStuckMs, 0xFFFFFFFFu - 10));
}

}  // namespace

int main() {
  testConfirmedAfterAMinuteWithNetwork();
  testNeverWithoutNetwork();
  testDeliberateRestartConfirmsEarly();
  testAskedForUntilItWorked();
  testStuckLoop();
  return finishSuite("boot trial");
}
