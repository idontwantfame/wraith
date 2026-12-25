// Host stand-in for the mDNS responder.
#pragma once

#include <string>

struct FakeMdns {
  std::string name;
  bool begin(const char* host) {
    name = host;
    return true;
  }
  void end() { name.clear(); }
  void addService(const char*, const char*, int) {}
};
inline FakeMdns MDNS;
