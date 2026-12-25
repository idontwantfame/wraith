// Host stand-in for the captive portal's DNS server.
#pragma once

#include "WString.h"

struct DNSServer {
  bool running = false;
  bool start(int, const char*, const IPAddress&) { return running = true; }
  void stop() { running = false; }
  void processNextRequest() {}
};
