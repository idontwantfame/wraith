// setup_access.h — what may be done while Wraith's open setup network is up.
//
// Anyone nearby can join that network, so this is an allow-list, matched on the
// exact method and path: read the status, scan for Wi-Fi, choose a network, and
// stop fog. STOP is allowed because it can only make things safer, and the setup
// network can appear while fog runs (when the home Wi-Fi fails). Starting fog
// and everything else that acts on the machine or the device is refused.
//
// Pure logic (no Arduino), so it is host-tested (test/test_setup_access).
#pragma once

#include <stdint.h>
#include <string.h>

namespace fogger {

enum class SetupMethod : uint8_t { kGet, kPost, kOther };

inline bool setupNetworkAllows(SetupMethod method, const char* path) {
  struct Rule {
    SetupMethod method;
    const char* path;
  };
  static constexpr Rule kAllowed[] = {
      {SetupMethod::kGet, "/api/status"},
      {SetupMethod::kGet, "/api/wifi/scan"},
      {SetupMethod::kPost, "/api/wifi/connect"},
      {SetupMethod::kPost, "/api/fog/stop"},
      {SetupMethod::kPost, "/api/program/stop"},
  };
  if (path == nullptr) return false;
  for (const Rule& rule : kAllowed) {
    if (rule.method == method && strcmp(rule.path, path) == 0) return true;
  }
  return false;
}

}  // namespace fogger
