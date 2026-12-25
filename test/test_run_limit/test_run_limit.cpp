// test_run_limit.cpp — host unit tests for the fog run limit: continuous fog
// started from Wraith must end by itself, whoever started it, and nothing but a
// real stop may reset the clock.
//
// Run: pio test -e native -e native_tls
#include <cstdint>
#include <cstdio>

#include "run_limit.h"
#include "stop_confirm.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    if (!(cond)) {                                                        \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);         \
      ++g_failures;                                                       \
    }                                                                     \
  } while (0)

using fogger::isValidRunLimitMinutes;
using fogger::kRunLimitDefaultMinutes;
using fogger::OutputReading;
using fogger::OutputSample;
using fogger::RunLimit;
using fogger::runLimitMs;
using fogger::runLimitOrDefault;
using fogger::kStopConfirmMs;
using fogger::StopConfirm;

constexpr uint32_t kMinute = 60000;
constexpr uint32_t kLimit = 10 * kMinute;

OutputSample on(uint32_t frameMs) { return {OutputReading::kOn, frameMs}; }
OutputSample off(uint32_t frameMs) { return {OutputReading::kOff, frameMs}; }
const OutputSample kUnknown{};

void testSettingRange() {
  CHECK(kRunLimitDefaultMinutes == 10);
  CHECK(isValidRunLimitMinutes(1));
  CHECK(isValidRunLimitMinutes(120));
  CHECK(!isValidRunLimitMinutes(0));  // there is no "unlimited"
  CHECK(!isValidRunLimitMinutes(-1));
  CHECK(!isValidRunLimitMinutes(121));
  CHECK(!isValidRunLimitMinutes(65536 + 10));  // must not wrap into range
  // A damaged stored value falls back to the default, never to "no limit".
  CHECK(runLimitOrDefault(0) == kRunLimitDefaultMinutes);
  CHECK(runLimitOrDefault(65535) == kRunLimitDefaultMinutes);
  CHECK(runLimitOrDefault(45) == 45);
  CHECK(runLimitMs(10) == 600000);
  CHECK(runLimitMs(120) == 7200000);
}

void testExpiresAtTheLimit() {
  RunLimit r;
  CHECK(!r.expired(kLimit * 2, kLimit));  // nothing running
  CHECK(r.remainingMs(0, kLimit) == 0);
  r.start(1000);
  r.observe(on(3000));
  CHECK(!r.expired(1000 + kLimit - 1, kLimit));
  CHECK(r.remainingMs(1000 + kLimit - 1, kLimit) == 1);
  CHECK(r.expired(1000 + kLimit, kLimit));
  CHECK(r.remainingMs(1000 + kLimit, kLimit) == 0);
}

void testStartingAgainDoesNotExtend() {
  // An automation that keeps sending ON must not push the limit back.
  RunLimit r;
  r.start(0);
  for (uint32_t t = kMinute; t < kLimit; t += kMinute) {
    r.observe(on(t));
    r.start(t);
  }
  CHECK(r.expired(kLimit, kLimit));
}

void testStaysExpiredUntilStopped() {
  // The limit's STOP can fail to be written, and a START can then replace it.
  // That START must not get a fresh period: only a delivered STOP ends the run.
  RunLimit r;
  r.start(0);
  r.observe(on(2000));
  CHECK(r.expired(kLimit, kLimit));
  r.start(kLimit + 100);
  r.startDelivered(kLimit + 200);
  r.observe(on(kLimit + 300));
  CHECK(r.expired(kLimit + 400, kLimit));
  CHECK(r.remainingMs(kLimit + 400, kLimit) == 0);
  r.end();
  CHECK(!r.expired(kLimit + 500, kLimit));
}

void testStopEndsTheRun() {
  RunLimit r;
  r.start(0);
  r.end();
  CHECK(!r.expired(kLimit, kLimit));
  r.start(5 * kMinute);  // a new run gets the full time
  CHECK(!r.expired(kLimit, kLimit));
  CHECK(r.expired(15 * kMinute, kLimit));
}

void testMachineStoppedItself() {
  // Its own button, or its protection: the next run must not inherit the clock.
  RunLimit r;
  r.start(0);
  CHECK(!r.observe(on(2000)));
  CHECK(!r.observe(off(3 * kMinute - 200)));  // one odd frame ends nothing
  CHECK(r.remainingMs(3 * kMinute, kLimit) > 0);
  CHECK(r.observe(off(3 * kMinute)));         // reported once, so it gets one STOP
  CHECK(!r.observe(off(3 * kMinute + 200)));
  CHECK(r.remainingMs(3 * kMinute, kLimit) == 0);
  r.start(9 * kMinute);
  CHECK(!r.expired(kLimit, kLimit));
  CHECK(r.expired(19 * kMinute, kLimit));
}

void testRefusedStart() {
  RunLimit r;
  r.start(0);
  r.observe(off(500));  // switching lag: still counted as running
  CHECK(r.remainingMs(500, kLimit) > 0);
  r.observe(off(3300));
  CHECK(r.observe(off(3500)));  // never came on
  CHECK(r.remainingMs(3500, kLimit) == 0);
}

void testSlowStartWrite() {
  // The write can block for seconds. "Off" frames from before the machine had
  // time to act on it must not cancel the clock of a run that then begins.
  RunLimit r;
  r.start(0);
  r.startDelivered(3500);
  r.observe(off(3600));
  r.observe(off(3500 + 900));
  r.observe(on(3500 + 1200));
  CHECK(!r.expired(kLimit - 1, kLimit));
  CHECK(r.expired(kLimit, kLimit));  // still counted from the first attempt
  // A refusal is still noticed, measured from the delivery.
  RunLimit refused;
  refused.start(0);
  refused.startDelivered(3500);
  refused.observe(off(3500 + 2800));
  refused.observe(off(3500 + 3000));
  CHECK(refused.remainingMs(6500, kLimit) == 0);
  // A delivery with no run going (a STOP got in between) starts nothing.
  RunLimit idle;
  idle.startDelivered(100);
  CHECK(!idle.expired(kLimit * 2, kLimit));
}

void testMissingTelemetryKeepsTheClock() {
  // No data (link down, or a silent machine) is not proof that fog stopped.
  RunLimit r;
  r.start(0);
  r.observe(on(2000));
  for (uint32_t t = 0; t < kLimit; t += kMinute) r.observe(kUnknown);
  r.observe(off(0));  // a frame from before the run settles nothing either
  CHECK(r.expired(kLimit, kLimit));
}

void testLimitChangedDuringARun() {
  RunLimit r;
  r.start(0);
  CHECK(!r.expired(5 * kMinute, 10 * kMinute));
  CHECK(r.expired(5 * kMinute, 2 * kMinute));  // lowered: applies at once
  CHECK(!r.expired(15 * kMinute, 20 * kMinute));
}

void testClockWrap() {
  RunLimit r;
  const uint32_t start = 0xFFFFFF00u;  // millis() wraps during this run
  r.start(start);
  CHECK(!r.expired(start + kLimit - 1, kLimit));
  CHECK(r.expired(start + kLimit, kLimit));
}

// --- StopConfirm ---------------------------------------------------------------

void testStopThatWorked() {
  StopConfirm s;
  CHECK(!s.observe(on(100)));  // nothing delivered yet
  s.delivered(1000);
  CHECK(!s.observe(on(1200)));  // the machine is still switching
  CHECK(!s.observe(off(2100)));
  CHECK(!s.observe(off(2300)));
  CHECK(!s.observe(on(9000)));  // fog started at the machine later: not ours to stop
}

void testStopThatWasMissed() {
  StopConfirm s;
  s.delivered(1000);
  CHECK(!s.observe(on(2500)));
  CHECK(!s.observe(on(1000 + kStopConfirmMs - 1)));
  CHECK(s.observe(on(1000 + kStopConfirmMs)));
  CHECK(!s.observe(on(1000 + kStopConfirmMs + 200)));  // asked once per delivered STOP
  s.delivered(4000);
  CHECK(s.observe(on(4000 + kStopConfirmMs)));  // missed again: ask again
}

void testStopConfirmIgnoresOddAndMissingFrames() {
  StopConfirm s;
  s.delivered(1000);
  CHECK(!s.observe(off(2100)));  // one odd frame is no confirmation
  CHECK(!s.observe(off(2100)));
  CHECK(!s.observe(kUnknown));
  CHECK(s.observe(on(3500)));
}

void testStartEndsTheWait() {
  StopConfirm s;
  s.delivered(1000);
  s.cancel();
  CHECK(!s.observe(on(5000)));
}

void testStopConfirmClockWrap() {
  StopConfirm s;
  s.delivered(0xFFFFFF00u);
  CHECK(!s.observe(on(0x00000100u)));
  CHECK(s.observe(on(0xFFFFFF00u + kStopConfirmMs)));
}

}  // namespace

int main() {
  testSettingRange();
  testExpiresAtTheLimit();
  testStartingAgainDoesNotExtend();
  testStaysExpiredUntilStopped();
  testStopEndsTheRun();
  testMachineStoppedItself();
  testRefusedStart();
  testSlowStartWrite();
  testMissingTelemetryKeepsTheClock();
  testLimitChangedDuringARun();
  testClockWrap();
  testStopThatWorked();
  testStopThatWasMissed();
  testStopConfirmIgnoresOddAndMissingFrames();
  testStartEndsTheWait();
  testStopConfirmClockWrap();
  if (g_failures == 0) std::printf("OK: all run limit tests passed\n");
  return g_failures == 0 ? 0 : 1;
}
