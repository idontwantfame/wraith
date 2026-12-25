// test_fog_control.cpp — runs the real BLE client (src/fogger_ble.cpp) against a
// model machine: whatever the link, the bridge or another task does, fog that
// Wraith may have started must end, and must end on the machine it runs on.
//
// Run: pio test -e native -e native_tls
#include <cstdlib>
#include <new>

#include "check.h"
#include "machine_sim.h"

static bool g_failNextAllocation = false;
void* operator new(size_t n) {
  void* p = g_failNextAllocation ? nullptr : std::malloc(n);
  g_failNextAllocation = false;
  if (p == nullptr) throw std::bad_alloc();
  return p;
}
[[gnu::noinline]] void operator delete(void* p) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {

using fogger::TargetResult;
using sim::Controller;
using sim::dropLink;
using sim::g_world;
using sim::kMachineA;
using sim::kMachineB;
using sim::kMinute;
using sim::kSecond;
using sim::Machine;

constexpr uint32_t kConnectMs = 3 * kSecond;    // boot to a live link, STOP confirmed
constexpr uint32_t kReconnectMs = 20 * kSecond;

// --- the run limit ------------------------------------------------------------

void testFogEndsAtTheLimit() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  const int stopsBefore = m.stops;
  CHECK(c.start());
  c.run(9 * kMinute);
  CHECK(m.output);
  CHECK(c.ble.snapshot().runRemainingMs > 0);
  c.run(kMinute + 2 * kSecond);
  CHECK(!m.output);
  c.run(30 * kMinute);
  CHECK(!m.output);
  CHECK(m.stops == stopsBefore + 1);  // one STOP, not a stream of them
}

void testRepeatedStartDoesNotExtendTheRun() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  for (int i = 0; i < 19; ++i) {
    c.run(30 * kSecond);
    c.start();
  }
  CHECK(m.output);
  c.run(33 * kSecond);
  CHECK(!m.output);
}

void testNewLimitAppliesToARunningRun() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(5 * kMinute);
  c.ble.setRunLimitMinutes(2);
  c.run(2 * kSecond);
  CHECK(!m.output);
}

void testLimitWorksWithoutTelemetry() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(2 * kSecond);
  m.sendsFrames = false;
  c.run(10 * kMinute + 3 * kSecond);
  CHECK(!m.output);
}

void testLimitStopIsRetriedOverANewerStart() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(9 * kMinute + 59 * kSecond);
  g_world.failWrites = 1000000;
  c.run(20 * kSecond);
  c.start();
  c.run(100);
  c.start();
  g_world.failWrites = 0;
  c.run(5 * kSecond);
  CHECK(!m.output);  // a START over an unsent STOP buys no extra time
}

void testStartDuringTheLimitsStopIsANewRun() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(9 * kMinute + 59 * kSecond);
  g_world.duringWrite = [&](const uint8_t* d) {
    if (d[2] == fogger::kCmdFogStop) c.ble.requestFogStart();
  };
  c.run(5 * kSecond);
  CHECK(m.output);
  CHECK(c.ble.snapshot().runRemainingMs > 590 * kSecond);
  c.run(10 * kMinute);
  CHECK(!m.output);
}

void testUnacknowledgedStartIsTimed() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  g_world.loseAcks = 1;
  c.start();
  c.run(5 * kSecond);
  CHECK(m.output);
  c.run(10 * kMinute);
  CHECK(!m.output);
}

// --- STOP reaches the machine -------------------------------------------------

void testEveryNewLinkStartsWithAStop() {
  // The controller restarted while fog was on: it knows nothing about the run.
  Machine& m = sim::reset();
  m.output = m.wanted = true;
  Controller c;
  c.run(kConnectMs);
  CHECK(m.stops == 1);
  CHECK(!m.output);
  CHECK(m.starts == 0);
}

void testLimitStopTheMachineMissedIsSentAgain() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(9 * kMinute);
  m.dropStops = 1;  // the bridge acknowledges it, the machine never sees it
  c.run(kMinute + 5 * kSecond);
  CHECK(!m.output);
}

void testUserStopTheMachineMissedIsSentAgain() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(kMinute);
  m.dropStops = 2;
  CHECK(c.stop());
  c.run(7 * kSecond);
  CHECK(!m.output);
}

void testResentStopNeverOverridesANewerStart() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(kMinute);
  m.dropStops = 1;
  c.stop();
  c.run(kSecond);
  c.start();  // still running (the STOP was missed) and wanted again
  c.run(10 * kSecond);
  CHECK(m.output);
  CHECK(c.ble.snapshot().runRemainingMs > 0);
}

void testFogStartedAtTheMachineIsLeftAlone() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kMinute);  // linked, the STOP on connect confirmed long ago
  const int stops = m.stops;
  sim::press(m, true);
  c.run(kMinute);
  CHECK(m.output);
  CHECK(m.stops == stops);
}

// --- one odd status frame -----------------------------------------------------

void testOneOddFrameDoesNotEndARun() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(3 * kMinute);
  m.glitchFrames = 1;
  c.run(2 * kSecond);
  CHECK(m.output);
  CHECK(c.ble.snapshot().runRemainingMs > 0);
}

void testMachineButtonEndsTheRunAndTheNextOneIsWhole() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(3 * kMinute);
  const int stops = m.stops;
  sim::press(m, false);
  c.run(2 * kSecond);
  CHECK(m.stops == stops + 1);  // make sure it stays off
  CHECK(c.ble.snapshot().runRemainingMs == 0);
  c.run(kMinute);
  c.start();
  c.run(9 * kMinute);
  CHECK(m.output);
  c.run(kMinute + 3 * kSecond);
  CHECK(!m.output);
}

// --- the link drops -----------------------------------------------------------

void testDropMidFogStopsOnReconnect() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(5 * kMinute);
  dropLink(false);
  c.run(20 * kSecond);
  CHECK(m.output);
  CHECK(c.ble.stopOwed());
  m.reachable = true;
  c.run(kReconnectMs);
  CHECK(!m.output);
  CHECK(!c.ble.stopOwed());
}

void testDropBeforeTheFirstOnFrameIsStillFog() {
  // START was written, but no frame has shown output yet.
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(200);
  CHECK(c.ble.fogExpected());
  dropLink(false);
  c.run(kSecond);
  CHECK(m.output);
  CHECK(c.ble.stopOwed());
  CHECK(c.ble.fogExpected());
  m.reachable = true;
  c.run(kReconnectMs);
  CHECK(!m.output);
  CHECK(!c.ble.fogExpected());
}

void testDropAfterAnUnacknowledgedStartIsStillFog() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  g_world.loseAcks = 1;
  c.start();
  c.step();
  c.step();
  dropLink(true);
  c.step();
  CHECK(c.ble.stopOwed());
  c.run(kReconnectMs);
  CHECK(!m.output);
}

void testIdleDropOwesNothing() {
  sim::reset();
  Controller c;
  c.run(kMinute);
  dropLink(false);
  c.run(kSecond);
  CHECK(!c.ble.stopOwed());
  CHECK(!c.ble.fogExpected());
}

void testStartRacingADropNeverIgnitesLater() {
  // The web task has just checked that the link is up when it goes down, mid-fog:
  // its START must neither survive to the next link nor lose the pending STOP.
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(kMinute);
  const int starts = m.starts;
  g_onNextMillis = [&] {
    dropLink(true);
    c.ble.loop();
  };
  CHECK(!c.ble.requestFogStart());
  CHECK(c.ble.stopPending());
  c.run(kReconnectMs);
  CHECK(m.starts == starts);
  CHECK(!m.output);
}

void testStartIsRefusedWithoutALink() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  dropLink(false);
  c.run(kSecond);
  CHECK(!c.start());
  CHECK(!c.stop());  // not sent now, but it stays pending
  CHECK(c.ble.stopPending());
  m.reachable = true;
  c.run(kReconnectMs);
  CHECK(m.starts == 0);
  CHECK(!c.ble.stopPending());
}

// --- choosing another machine ---------------------------------------------------

void testDisconnectMidFogOwesNothingOnceStopped() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(kMinute);
  CHECK(c.ble.setTarget("") == TargetResult::kAccepted);
  c.run(kMinute);
  CHECK(!m.output);
  CHECK(!c.ble.stopOwed());
  CHECK(!c.ble.stopPending());
  CHECK(!c.ble.connected());
}

void testSwitchIsRefusedWhileAStopIsPending() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(kMinute);
  dropLink(false);
  c.run(5 * kSecond);
  sim::machineB().reachable = true;
  CHECK(c.ble.setTarget(kMachineB) == TargetResult::kStopPending);
  c.run(kReconnectMs);
  CHECK(c.ble.targetMac() == kMachineA);
  m.reachable = true;
  c.run(kReconnectMs);
  CHECK(!m.output);  // the machine that was fogging got the STOP
  CHECK(c.ble.setTarget(kMachineB) == TargetResult::kAccepted);
  c.run(kReconnectMs);
  CHECK(c.ble.connected());
  CHECK(c.ble.targetMac() == kMachineB);
}

void testForcedSwitchGivesUpThePendingStop() {
  sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(kMinute);
  dropLink(false);
  c.run(5 * kSecond);
  sim::machineB().reachable = true;
  CHECK(c.ble.setTarget(kMachineB, /*abandonStop=*/true) == TargetResult::kAccepted);
  c.run(kReconnectMs);
  CHECK(c.ble.connected());
  CHECK(c.ble.targetMac() == kMachineB);
  CHECK(!c.ble.stopOwed());
}

void testSwitchWaitsUntilTheOldMachineIsStopped() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(kMinute);
  g_world.failWrites = 5;
  sim::machineB().reachable = true;
  CHECK(c.ble.setTarget(kMachineB) == TargetResult::kAccepted);
  c.run(kReconnectMs);
  CHECK(!m.output);
  CHECK(c.ble.targetMac() == kMachineB);
  CHECK(c.ble.connected());
}

void testSelectingTheSameMachineKeepsTheLink() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(5 * kSecond);
  CHECK(c.ble.setTarget(kMachineA) == TargetResult::kAccepted);
  c.run(kSecond);
  CHECK(m.output);
  CHECK(c.ble.connected());
}

void testLateFramesOfTheOldMachineAreIgnored() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(kMinute);
  CHECK(c.ble.setTarget(kMachineB) == TargetResult::kAccepted);
  while (g_world.client.up) c.step();
  c.step();
  m.output = true;
  sim::sendFrame(m);  // sent before its STOP took effect
  CHECK(!c.ble.snapshot().status.valid);
  c.run(5 * kSecond);
  CHECK(!c.ble.stopPending());  // machine B, not in range yet, owes nothing
}

void testStopGoesOutWhileASwitchHasNoMemory() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(5 * kSecond);
  // Longer than a real address, so that copying it needs memory on any computer.
  const std::string longName = std::string(kMachineB) + "-0123456789-0123456789";
  CHECK(c.ble.setTarget(longName) == TargetResult::kAccepted);
  CHECK(c.stop());
  for (int i = 0; i < 400; ++i) {
    sim::advance(sim::kTickMs);
    g_failNextAllocation = true;
    try {
      c.ble.loop();
    } catch (const std::bad_alloc&) {  // as main.cpp does
    }
    g_failNextAllocation = false;
  }
  CHECK(!m.output);
  CHECK(c.ble.connected());  // still waiting to switch
}

// --- a bridge that stops answering ----------------------------------------------

void testHungWriteDropsTheLink() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(kMinute);
  g_world.bridgeHangs = true;
  g_world.otherTask = [&] { c.ble.dropStuckLink(); };
  const uint32_t before = g_nowMs;
  c.stop();
  c.step();
  CHECK(g_nowMs - before < 4 * kSecond);  // not the stack's 30 s
  g_world.bridgeHangs = false;
  c.run(kReconnectMs);
  CHECK(!m.output);
}

void testHealthyWritesKeepTheLink() {
  sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  for (int i = 0; i < 20; ++i) {
    c.run(kSecond);
    c.ble.dropStuckLink();
    CHECK(c.ble.connected());
  }
}

// --- the rest -------------------------------------------------------------------

void testPowerOffStopsAndRefusesStart() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(kMinute);
  CHECK(c.ble.requestPowerOff());
  c.run(2 * kSecond);
  CHECK(!m.output);
  CHECK(m.powerOffs == 1);
  CHECK(c.ble.snapshot().runRemainingMs == 0);
  CHECK(!c.start());
}

void testNoStartOnceStartsAreInhibited() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.ble.requestFogStart();  // latched, not written yet
  c.ble.inhibitStarts();
  c.run(5 * kSecond);
  CHECK(m.starts == 0);
  CHECK(!c.ble.requestFogStart());
}

void testScanKeepsNoResults() {
  // The library otherwise stores every device it ever hears, until memory is gone.
  sim::reset();
  sim::machineB().reachable = true;
  Controller c("");  // discover only
  c.run(kSecond);
  CHECK(g_world.scan.maxResults == 0);
  CHECK(c.ble.discoveredMachines().size() == 2);  // the picker still fills
}

}  // namespace

int main() {
  testFogEndsAtTheLimit();
  testRepeatedStartDoesNotExtendTheRun();
  testNewLimitAppliesToARunningRun();
  testLimitWorksWithoutTelemetry();
  testLimitStopIsRetriedOverANewerStart();
  testStartDuringTheLimitsStopIsANewRun();
  testUnacknowledgedStartIsTimed();
  testEveryNewLinkStartsWithAStop();
  testLimitStopTheMachineMissedIsSentAgain();
  testUserStopTheMachineMissedIsSentAgain();
  testResentStopNeverOverridesANewerStart();
  testFogStartedAtTheMachineIsLeftAlone();
  testOneOddFrameDoesNotEndARun();
  testMachineButtonEndsTheRunAndTheNextOneIsWhole();
  testDropMidFogStopsOnReconnect();
  testDropBeforeTheFirstOnFrameIsStillFog();
  testDropAfterAnUnacknowledgedStartIsStillFog();
  testIdleDropOwesNothing();
  testStartRacingADropNeverIgnitesLater();
  testStartIsRefusedWithoutALink();
  testDisconnectMidFogOwesNothingOnceStopped();
  testSwitchIsRefusedWhileAStopIsPending();
  testForcedSwitchGivesUpThePendingStop();
  testSwitchWaitsUntilTheOldMachineIsStopped();
  testSelectingTheSameMachineKeepsTheLink();
  testLateFramesOfTheOldMachineAreIgnored();
  testStopGoesOutWhileASwitchHasNoMemory();
  testHungWriteDropsTheLink();
  testHealthyWritesKeepTheLink();
  testPowerOffStopsAndRefusesStart();
  testNoStartOnceStartsAreInhibited();
  testScanKeepsNoResults();
  return finishSuite("fog control");
}
