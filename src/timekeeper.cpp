// timekeeper.cpp — SNTP + timezone. See timekeeper.h.
#include "timekeeper.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace fogger {
namespace {
// Any epoch past this (2023-11) means SNTP has set a real time, not the 1970 boot clock.
constexpr time_t kPlausibleEpoch = 1700000000;

SemaphoreHandle_t asMutex(void* h) { return static_cast<SemaphoreHandle_t>(h); }

class Lock {
 public:
  explicit Lock(void* m) : m_(m) {
    if (m_) xSemaphoreTake(asMutex(m_), portMAX_DELAY);
  }
  ~Lock() {
    if (m_) xSemaphoreGive(asMutex(m_));
  }
  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;

 private:
  void* m_;
};
}  // namespace

void TimeKeeper::begin(const TimeConfig& cfg) {
  if (mutex_ == nullptr) mutex_ = xSemaphoreCreateMutex();
  cfg_ = cfg;
  // configTzTime sets TZ and starts the SNTP client; it syncs when the network
  // is reachable, so it is safe to call before Wi-Fi is up.
  Lock lock(mutex_);
  configTzTime(cfg_.tz.c_str(), cfg_.ntp1.c_str(), cfg_.ntp2.c_str(), nullptr);
  started_ = true;
  log_i("time: SNTP started, tz=%s", cfg_.tz.c_str());
}

void TimeKeeper::applyTimezone(const std::string& tz) {
  Lock lock(mutex_);  // serialise setenv/tzset against localtime_r readers
  cfg_.tz = tz;
  setenv("TZ", tz.c_str(), 1);
  tzset();
  log_i("time: timezone set to %s", tz.c_str());
}

bool TimeKeeper::synced() const { return time(nullptr) > kPlausibleEpoch; }

std::string TimeKeeper::isoUtc() const {
  if (!synced()) return "";
  time_t now = time(nullptr);
  struct tm tm;
  gmtime_r(&now, &tm);
  char buf[25];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
  return std::string(buf);
}

std::string TimeKeeper::localString() const {
  if (!synced()) return "";
  time_t now = time(nullptr);
  struct tm tm;
  {
    Lock lock(mutex_);  // localtime_r reads TZ; don't race applyTimezone
    localtime_r(&now, &tm);
  }
  char buf[20];
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
  return std::string(buf);
}

}  // namespace fogger
