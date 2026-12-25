// test_setup_access.cpp — host unit tests for what Wraith's open setup network
// may do: anyone nearby can join it, so only setup itself and STOP are allowed.
//
// Run: pio test -e native -e native_tls
#include <cstdio>

#include "setup_access.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    if (!(cond)) {                                                        \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);         \
      ++g_failures;                                                       \
    }                                                                     \
  } while (0)

using fogger::SetupMethod;
using fogger::setupNetworkAllows;

constexpr SetupMethod kGet = SetupMethod::kGet;
constexpr SetupMethod kPost = SetupMethod::kPost;
constexpr SetupMethod kOther = SetupMethod::kOther;

void testSetupRequests() {
  CHECK(setupNetworkAllows(kGet, "/api/status"));
  CHECK(setupNetworkAllows(kGet, "/api/wifi/scan"));
  CHECK(setupNetworkAllows(kPost, "/api/wifi/connect"));
}

void testStopIsAllowed() {
  CHECK(setupNetworkAllows(kPost, "/api/fog/stop"));
  CHECK(setupNetworkAllows(kPost, "/api/program/stop"));
}

void testEverythingElseIsRefused() {
  const char* const refused[] = {
      "/api/fog/arm",    "/api/fog/start",    "/api/fog/limit",      "/api/program/start",
      "/api/density",    "/api/fan",          "/api/machine/select", "/api/machine/disconnect",
      "/api/machine/power_off",               "/api/mqtt",           "/api/time",
      "/api/hostname",   "/api/reboot",       "/api/factory_reset",  "/api/wifi/forget",
      "/api/ota",        "/",                 "",
  };
  for (const char* path : refused) CHECK(!setupNetworkAllows(kPost, path));
  CHECK(!setupNetworkAllows(kGet, "/api/config"));
  CHECK(!setupNetworkAllows(kGet, "/api/machines"));
}

void testMethodAndPathMustMatchExactly() {
  CHECK(!setupNetworkAllows(kGet, "/api/fog/stop"));
  CHECK(!setupNetworkAllows(kOther, "/api/fog/stop"));
  CHECK(!setupNetworkAllows(kPost, "/api/status"));
  CHECK(!setupNetworkAllows(kPost, "/api/fog/stop/"));
  CHECK(!setupNetworkAllows(kPost, "/api/fog/stop/../start"));
  CHECK(!setupNetworkAllows(kPost, "/api/fog/sto"));
  CHECK(!setupNetworkAllows(kPost, "/API/FOG/STOP"));
  CHECK(!setupNetworkAllows(kPost, nullptr));
}

}  // namespace

int main() {
  testSetupRequests();
  testStopIsAllowed();
  testEverythingElseIsRefused();
  testMethodAndPathMustMatchExactly();
  if (g_failures == 0) std::printf("OK: all setup network tests passed\n");
  return g_failures == 0 ? 0 : 1;
}
