// test_fog_programs.cpp — runs the real sequencer and BLE client against a model
// machine: a program must end when the machine refuses or stops fog, and must
// not be cut short by anything else.
//
// Run: pio test -e native -e native_tls
#include "check.h"
#include "machine_sim.h"

namespace {

using sim::Controller;
using sim::kMinute;
using sim::kSecond;
using sim::Machine;

constexpr uint32_t kConnectMs = 3 * kSecond;

void testProgramRunsAllItsPulses() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  CHECK(c.runProgram(5 * kSecond, 5 * kSecond, 3));
  c.run(2 * kSecond);
  CHECK(m.output);
  c.run(kMinute);
  CHECK(!m.output);
  CHECK(m.starts == 3);
  CHECK(c.lastStop() == "completed");
}

void testRefusedPulsesEndTheProgram(uint32_t onMs, int mostStarts) {
  Machine& m = sim::reset();
  m.refusesStart = true;
  Controller c;
  c.run(kConnectMs);
  c.runProgram(onMs, kSecond, 100);
  c.run(20 * (onMs + kSecond));
  CHECK(!c.seq.running());
  CHECK(m.starts <= mostStarts);
  CHECK(c.lastStop() == "machine did not start");
}

void testOneSilentPulseIsForgiven() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.runProgram(2 * kSecond, kSecond, 8);
  for (int pulse = 0; pulse < 8; ++pulse) {
    m.refusesStart = pulse % 2 == 1;  // never two in a row
    c.run(3 * kSecond);
  }
  c.run(kSecond);
  CHECK(m.starts == 8);
  CHECK(c.lastStop() == "completed");
}

void testPulsesWithoutTelemetryDecideNothing() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  m.sendsFrames = false;
  c.runProgram(2 * kSecond, kSecond, 6);
  c.run(20 * kSecond);
  CHECK(m.starts == 6);
  CHECK(c.lastStop() == "completed");
}

void testMachineButtonEndsTheProgram() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.runProgram(10 * kSecond, 5 * kSecond, 5);
  c.run(4 * kSecond);
  sim::press(m, false);
  c.run(kMinute);
  CHECK(m.starts == 1);
  CHECK(!m.output);
  CHECK(c.lastStop() == "machine stopped");
}

void testOneOddFrameDoesNotEndTheProgram() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.runProgram(10 * kSecond, 5 * kSecond, 2);
  c.run(5 * kSecond);
  m.glitchFrames = 1;
  c.run(kMinute);
  CHECK(m.starts == 2);
  CHECK(c.lastStop() == "completed");
}

void testProgramAfterAManualRunHasItsOwnTime() {
  // 9:30 into a manual run with a 10 min limit: the program must not inherit it.
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.start();
  c.run(9 * kMinute + 30 * kSecond);
  const int stops = m.stops;
  CHECK(c.runProgram(kMinute, 5 * kSecond, 2));
  c.run(kSecond);
  CHECK(m.stops == stops + 1);  // the manual run ends first, with a real STOP
  c.run(40 * kSecond);
  CHECK(c.seq.running());
  CHECK(m.output);
  c.run(2 * kMinute);
  CHECK(c.lastStop() == "completed");
  CHECK(!m.output);
}

void testLongestPulseFitsTheShortestLimit() {
  sim::reset();
  Controller c(sim::kMachineA, /*limitMinutes=*/1);
  c.run(kConnectMs);
  c.runProgram(kMinute, 200, 5);
  c.run(5 * (kMinute + 200) + kSecond);
  CHECK(c.lastStop() == "completed");
}

void testLinkLossEndsTheProgram() {
  Machine& m = sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.runProgram(10 * kSecond, 5 * kSecond, 5);
  c.run(3 * kSecond);
  sim::dropLink(true);
  c.run(kMinute);
  CHECK(!m.output);
  CHECK(m.starts == 1);
  CHECK(c.lastStop() == "link lost");
}

void testProgramNeedsALink() {
  Machine& m = sim::reset();
  m.reachable = false;
  Controller c;
  c.run(kConnectMs);
  CHECK(!c.runProgram(kSecond, kSecond, 1));
}

void testRuntimeCap() {
  sim::reset();
  Controller c;
  c.run(kConnectMs);
  c.runProgram(kSecond, 30 * kSecond, 0);  // until stopped
  c.run(119 * kMinute);
  CHECK(c.seq.running());
  c.run(2 * kMinute);
  CHECK(!c.seq.running());
  CHECK(c.lastStop() == "runtime cap");
}

}  // namespace

int main() {
  testProgramRunsAllItsPulses();
  testRefusedPulsesEndTheProgram(4 * kSecond, 1);
  testRefusedPulsesEndTheProgram(2 * kSecond, 2);
  testRefusedPulsesEndTheProgram(1500, 2);
  testOneSilentPulseIsForgiven();
  testPulsesWithoutTelemetryDecideNothing();
  testMachineButtonEndsTheProgram();
  testOneOddFrameDoesNotEndTheProgram();
  testProgramAfterAManualRunHasItsOwnTime();
  testLongestPulseFitsTheShortestLimit();
  testLinkLossEndsTheProgram();
  testProgramNeedsALink();
  testRuntimeCap();
  return finishSuite("fog program");
}
