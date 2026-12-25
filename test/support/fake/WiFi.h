// Host stand-in for the Wi-Fi driver. A suite says which network is in range;
// begin() then joins it.
#pragma once

#include <string>

#include "Arduino.h"

enum wifi_mode_t { WIFI_OFF = 0, WIFI_STA = 1, WIFI_AP = 2, WIFI_AP_STA = 3 };
constexpr int WIFI_MODE_AP = 2;
enum wl_status_t { WL_IDLE_STATUS = 0, WL_CONNECTED = 3, WL_DISCONNECTED = 6 };
enum { WIFI_AUTH_OPEN = 0, WIFI_AUTH_WPA2_PSK = 3 };
enum { WIFI_ALL_CHANNEL_SCAN = 1, WIFI_CONNECT_AP_BY_SIGNAL = 0 };
enum arduino_event_id_t {
  ARDUINO_EVENT_WIFI_AP_STACONNECTED,
  ARDUINO_EVENT_WIFI_AP_STADISCONNECTED,
  ARDUINO_EVENT_WIFI_SCAN_DONE,
  ARDUINO_EVENT_WIFI_STA_CONNECTED,
  ARDUINO_EVENT_WIFI_STA_GOT_IP,
  ARDUINO_EVENT_WIFI_STA_DISCONNECTED
};
struct arduino_event_info_t {
  struct {
    int reason;
  } wifi_sta_disconnected;
};

struct FakeWifi {
  std::string inRange, password;  // the network that can be joined
  std::string joined;
  int mode_ = WIFI_OFF;
  int apClients = 0;
  int begins = 0;

  int getMode() const { return mode_; }
  bool mode(wifi_mode_t m) {
    mode_ = m;
    return true;
  }
  int begin(const char* ssid, const char* pass) {
    ++begins;
    joined = (!inRange.empty() && inRange == ssid && password == pass) ? ssid : "";
    return 0;
  }
  bool disconnect(bool = false, bool = false) {
    joined.clear();
    return true;
  }
  int status() const { return !joined.empty() && joined == inRange ? WL_CONNECTED : WL_DISCONNECTED; }
  bool softAP(const char*) { return true; }
  bool softAPdisconnect(bool) { return true; }
  int softAPgetStationNum() const { return apClients; }
  IPAddress softAPIP() const {
    return (mode_ & WIFI_AP) ? IPAddress(192, 168, 4, 1) : IPAddress();
  }
  IPAddress localIP() const {
    return status() == WL_CONNECTED ? IPAddress(192, 168, 1, 50) : IPAddress();
  }
  String SSID() const { return String(joined); }
  String SSID(int) const { return String("Neighbour"); }
  int RSSI() const { return -55; }
  int RSSI(int) const { return -80; }
  int encryptionType(int) const { return WIFI_AUTH_WPA2_PSK; }
  String BSSIDstr() const { return String("aa:bb:cc:dd:ee:ff"); }
  int channel() const { return 6; }
  int scan = -2;
  int scanComplete() const { return scan; }
  int scanNetworks(bool, bool) {
    scan = 1;
    return -1;
  }
  void scanDelete() { scan = -2; }
  void persistent(bool) {}
  void setAutoReconnect(bool) {}
  void setHostname(const char*) {}
  void setSleep(bool) {}
  void setScanMethod(int) {}
  void setSortMethod(int) {}
  template <typename Fn, typename... Rest>
  int onEvent(Fn&&, Rest&&...) {
    return 0;
  }
  const char* disconnectReasonName(int) const { return "reason"; }
};
inline FakeWifi WiFi;
