// Host stand-in for the parts of NimBLE-Arduino 2.x that src/fogger_ble.cpp
// uses. The bodies that need the model machine are in machine_sim.h.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#define BLE_ADDR_PUBLIC 0

struct NimBLEUUID {
  explicit NimBLEUUID(const char*) {}
};

struct NimBLEAddress {
  std::string value;
  NimBLEAddress(const std::string& address, int /*type*/) : value(address) {}
  explicit NimBLEAddress(const std::string& address) : value(address) {}
  std::string toString() const { return value; }
};

struct NimBLEAdvertisedDevice {
  std::string mac;
  std::string getName() const { return "CH9141BLE2U"; }
  bool isAdvertisingService(const NimBLEUUID&) const { return true; }
  NimBLEAddress getAddress() const { return NimBLEAddress(mac); }
  int getRSSI() const { return -60; }
};

struct NimBLEScanCallbacks {
  virtual ~NimBLEScanCallbacks() = default;
  virtual void onResult(const NimBLEAdvertisedDevice*) {}
};

struct NimBLEScan {
  NimBLEScanCallbacks* callbacks = nullptr;
  bool running = false;
  int maxResults = 0xFF;  // the library's default: keep every device
  void setScanCallbacks(NimBLEScanCallbacks* cb, bool) { callbacks = cb; }
  void setActiveScan(bool) {}
  void setInterval(int) {}
  void setWindow(int) {}
  void setMaxResults(uint8_t n) { maxResults = n; }
  bool start(uint32_t, bool) {
    running = true;
    return true;
  }
  bool stop() {
    running = false;
    return true;
  }
};

struct NimBLEClient;
struct NimBLEClientCallbacks {
  virtual ~NimBLEClientCallbacks() = default;
  virtual void onDisconnect(NimBLEClient*, int) {}
};

struct NimBLERemoteCharacteristic {
  using Notify = std::function<void(NimBLERemoteCharacteristic*, uint8_t*, size_t, bool)>;
  Notify notify;
  bool canNotify() const { return true; }
  bool subscribe(bool, Notify cb, bool) {
    notify = std::move(cb);
    return true;
  }
  bool writeValue(const uint8_t* data, size_t len, bool response);
};

struct NimBLERemoteService {
  NimBLERemoteCharacteristic* getCharacteristic(const char* uuid);
};

struct NimBLEClient {
  NimBLEClientCallbacks* callbacks = nullptr;
  bool up = false;
  std::string peer;
  void setClientCallbacks(NimBLEClientCallbacks* cb, bool) { callbacks = cb; }
  void setConnectTimeout(int) {}
  bool connect(const NimBLEAddress& address);
  bool isConnected() const { return up; }
  bool disconnect();
  int getRssi() const { return -60; }
  NimBLERemoteService* getService(const char*);
};

struct NimBLEDevice {
  static bool init(const char*) { return true; }
  static NimBLEScan* getScan();
  static NimBLEClient* createClient();
};
