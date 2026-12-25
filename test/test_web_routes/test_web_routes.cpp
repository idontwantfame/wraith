// test_web_routes.cpp — the HTTP routes: who may use them, when fog may start,
// machines, settings, and what happens when memory runs out.
// Firmware upload has its own file, test_ota_route.cpp.
#include <cstdlib>
#include <new>

#include "ota_route_tests.h"
#include "web_client.h"

// Lets one test act out a heap that is full: the n-th allocation from now throws.
static int g_allocationsLeft = -1;
static int g_refusedAllocations = 0;
void* operator new(size_t n) {
  if (g_allocationsLeft == 0) {
    ++g_refusedAllocations;
    throw std::bad_alloc();
  }
  if (g_allocationsLeft > 0) --g_allocationsLeft;
  void* p = std::malloc(n);
  if (p == nullptr) throw std::bad_alloc();
  return p;
}
[[gnu::noinline]] void operator delete(void* p) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {

using namespace sim;

struct Route {
  WebRequestMethod verb;
  const char* path;
};
// Every API route. testEveryRouteIsListed() fails when one is added but not listed.
constexpr Route kRoutes[] = {
    {HTTP_POST, "/api/fog/arm"},          {HTTP_POST, "/api/fog/start"},
    {HTTP_POST, "/api/fog/stop"},         {HTTP_POST, "/api/fog/limit"},
    {HTTP_POST, "/api/program/start"},    {HTTP_POST, "/api/program/stop"},
    {HTTP_POST, "/api/density"},          {HTTP_POST, "/api/fan"},
    {HTTP_GET, "/api/machines"},          {HTTP_POST, "/api/machine/select"},
    {HTTP_POST, "/api/machine/disconnect"}, {HTTP_POST, "/api/machine/power_off"},
    {HTTP_GET, "/api/status"},            {HTTP_GET, "/api/config"},
    {HTTP_GET, "/api/wifi/scan"},         {HTTP_POST, "/api/wifi/connect"},
    {HTTP_POST, "/api/wifi/forget"},      {HTTP_POST, "/api/mqtt"},
    {HTTP_POST, "/api/time"},             {HTTP_POST, "/api/hostname"},
    {HTTP_POST, "/api/reboot"},           {HTTP_POST, "/api/factory_reset"},
};

const std::string kMqttForm =
    R"({"enabled":true,"host":"broker.lan","port":1883,"transport":"mqtt","path":"/mqtt",)"
    R"("user":"u","pass":"p","base_topic":"wraith","allow_remote_ignition":false,)"
    R"("skip_hostname_check":false})";

std::string with(std::string json, const std::string& from, const std::string& to) {
  const size_t at = json.find(from);
  CHECK(at != std::string::npos);
  return json.replace(at, from.size(), to);
}

// --- Who may ask -------------------------------------------------------------------

void testForeignRequestsAreRefusedEverywhere() {
  Device d;
  Ask noHeader, foreignHost, foreignOrigin, otherPort;
  noHeader.xhr = false;
  foreignHost.host = "evil.example";
  foreignOrigin.origin = "http://evil.example";
  otherPort.origin = "http://192.168.1.50:8080";
  for (const Route& r : kRoutes) {
    for (const Ask& how : {noHeader, foreignHost, foreignOrigin, otherPort}) {
      const Reply reply = d.ask(r.verb, r.path, "{}", how);
      if (reply.code != 403) std::printf("  %s answered %d\n", r.path, reply.code);
      CHECK(reply.code == 403);
    }
  }
  CHECK(!d.web.rebootPending());
  Ask ours;
  ours.host = "WRAITH-TEST.local";
  ours.origin = "http://wraith-test.local";
  CHECK(d.get("/api/status", ours).code == 200);
}

void testSetupNetworkAllowsOnlyItsList() {
  Device d(/*setupMode=*/true);
  Ask overSetup;
  overSetup.host = "192.168.4.1";
  overSetup.overSetupNetwork = true;
  int allowed = 0;
  for (const Route& r : kRoutes) {
    const Reply reply = d.ask(r.verb, r.path, "{}", overSetup);
    if (reply.code == 403) {
      CHECK(reply.error().find("setup mode") != std::string::npos);
    } else {
      ++allowed;
    }
  }
  CHECK(allowed == 5);  // status, scan, choose a network, and both stops
  CHECK(d.post("/api/fog/stop", "", overSetup).ok());
  CHECK(!d.web.rebootPending());
}

void testUnknownPathsAndOtherMethods() {
  Device d;
  CHECK(d.get("/api/nothing").code == 404);
  // The JSON library would also answer these with a GET and an empty body.
  for (const char* path : {"/api/mqtt", "/api/time", "/api/fan", "/api/program/start"}) {
    CHECK(d.get(path).code == 404);
  }
  CHECK(d.get("/").text == "PAGE");
  CHECK(d.get("/some/page").text == "PAGE");
}

void testPortalRedirectsForeignNames() {
  Device d(/*setupMode=*/true);
  Ask probe;
  probe.host = "captive.apple.com";
  probe.overSetupNetwork = true;
  probe.xhr = false;
  for (const char* path : {"/", "/hotspot-detect.html", "/app.js"}) {
    const Reply r = d.get(path, probe);
    CHECK(r.code == 302 && r.location == "http://192.168.4.1/");
  }
}

void testBodiesThatCouldOverflowAreRefused() {
  Device d;
  Ask chunked;
  chunked.chunked = true;
  CHECK(d.post("/api/fan", R"({"value":50})", chunked).code == 404);
  CHECK(d.post("/api/fan", R"({"value":50})").ok());
  CHECK(d.post("/api/fan", "{\"value\":50" + std::string(3000, ' ') + "}").code == 413);
}

// --- Fog ----------------------------------------------------------------------------

void testStartNeedsAFreshArm() {
  Device d;
  CHECK(d.post("/api/fog/start").error() == "not armed");
  CHECK(d.post("/api/fog/arm").ok());
  CHECK(d.post("/api/fog/start").ok());
  CHECK(d.post("/api/fog/start").error() == "not armed");  // single use
  CHECK(d.post("/api/fog/arm").ok());
  d.run(9000);
  CHECK(d.post("/api/fog/start").error() == "not armed");  // too late
}

void testStopDisarms() {
  Device d;
  for (const char* stop : {"/api/fog/stop", "/api/program/stop"}) {
    CHECK(d.post("/api/fog/arm").ok());
    CHECK(d.post(stop).ok());
    CHECK(d.post("/api/fog/start").error() == "not armed");
  }
  d.run(2000);
  CHECK(!d.machine.output && d.machine.starts == 0);
}

void testStopWithoutALinkIsQueued() {
  Device d;
  d.startFog();
  dropLink(/*stillReachable=*/false);
  d.run(500);
  const Reply r = d.post("/api/fog/stop");
  CHECK(r.ok() && r.json["queued"] == true);
  CHECK(d.get("/api/status").json["ble"]["stop_pending"] == true);
  d.machine.reachable = true;
  d.run(10000);
  CHECK(!d.machine.output);
  CHECK(d.get("/api/status").json["ble"]["stop_pending"] == false);
  CHECK(!d.post("/api/fog/stop").json["queued"].is<bool>());
}

void testProgramFieldsAreChecked() {
  Device d;
  const auto start = [&](const char* body) {
    CHECK(d.post("/api/fog/arm").ok());
    return d.post("/api/program/start", body);
  };
  CHECK(!start(R"({"on_sec":5,"off_sec":5})").ok());                     // repeats missing
  CHECK(!start(R"({"on_sec":5,"off_sec":5,"repeats":-1})").ok());        // not "forever"
  CHECK(!start(R"({"on_sec":"5","off_sec":5,"repeats":1})").ok());
  CHECK(!start(R"({"on_sec":-5,"off_sec":5,"repeats":1})").ok());
  CHECK(!start(R"([])").ok());
  CHECK(!d.control.seq.running());
  CHECK(start(R"({"on_sec":2,"off_sec":3,"repeats":2})").ok());
  CHECK(d.control.seq.running());
  CHECK(d.post("/api/program/start", R"({"on_sec":2,"off_sec":3,"repeats":2})").error() ==
        "not armed");
  d.run(20000);
  CHECK(d.machine.starts == 2 && !d.machine.output);
}

void testRunLimitIsStoredAndLive() {
  Device d;
  for (const char* bad : {"{}", R"({"minutes":0})", R"({"minutes":121})", R"({"minutes":1.5})",
                          R"({"minutes":"5"})"}) {
    CHECK(!d.post("/api/fog/limit", bad).ok());
  }
  d.startFog();
  CHECK(d.post("/api/fog/limit", R"({"minutes":1})").ok());
  CHECK(d.config.get().runLimitMinutes == 1);
  d.run(50);  // the running fog picks it up on the next pass
  const int left = d.get("/api/status").json["ble"]["run_left_s"];
  CHECK(left > 50 && left <= 60);
  d.run(kMinute);
  CHECK(!d.machine.output);
}

void testDensityAndFanNeedNumbers() {
  Device d;
  CHECK(!d.post("/api/density", R"({"value":"high"})").ok());
  CHECK(!d.post("/api/fan", "{}").ok());
  CHECK(d.post("/api/density", R"({"value":25000})").ok());
}

// --- Machines ------------------------------------------------------------------------

void testSwitchWhileAStopIsPending() {
  Device d;
  d.startFog();
  dropLink(/*stillReachable=*/false);
  d.run(500);
  const std::string other = std::string(R"({"mac":")") + kMachineB + "\"}";
  const Reply refused = d.post("/api/machine/select", other);
  CHECK(refused.code == 409 && refused.json["stop_pending"] == true);
  CHECK(refused.error().find(kMachineA) != std::string::npos);
  CHECK(d.config.get().targetMac == kMachineA);
  CHECK(d.post("/api/machine/disconnect").code == 409);
  CHECK(d.post("/api/machine/select", with(other, "}", ",\"force\":true}")).ok());
  CHECK(d.config.get().targetMac == kMachineB);
}

void testSelectChecksTheAddress() {
  Device d;
  for (const char* bad : {"{}", R"({"mac":""})", R"({"mac":"nonsense"})", R"({"mac":5})"}) {
    CHECK(!d.post("/api/machine/select", bad).ok());
  }
  CHECK(d.config.get().targetMac == kMachineA);
  CHECK(d.post("/api/machine/disconnect").ok());
  CHECK(d.config.get().targetMac.empty());
}

void testPowerOffNeedsALink() {
  Device d;
  CHECK(d.post("/api/machine/power_off").ok());
  d.run(1000);
  CHECK(d.machine.powerOffs == 1);
  dropLink(false);
  d.run(500);
  CHECK(d.post("/api/machine/power_off").error() == "not connected");
}

// --- Settings --------------------------------------------------------------------------

void testMqttFormMustBeComplete() {
  Device d;
  CHECK(d.post("/api/mqtt", kMqttForm).ok());
  CHECK(d.web.rebootPending());
  const fogger::MqttSettings saved = d.config.get().mqtt;
  CHECK(saved.host == "broker.lan" && saved.pass == "p");
  JsonDocument form;
  deserializeJson(form, kMqttForm);
  for (JsonPair field : form.as<JsonObject>()) {
    JsonDocument partial = form;
    partial.remove(field.key());
    std::string body;
    serializeJson(partial, body);
    const Reply r = d.post("/api/mqtt", body);
    CHECK(!r.ok() && r.error().find(field.key().c_str()) != std::string::npos);
  }
  CHECK(!d.post("/api/mqtt", with(kMqttForm, "1883", "\"1883\"")).ok());
  CHECK(!d.post("/api/mqtt", with(kMqttForm, "\"enabled\":true", "\"enabled\":1")).ok());
  CHECK(!d.post("/api/mqtt", with(kMqttForm, "1883", "70000")).ok());
  const fogger::MqttSettings after = d.config.get().mqtt;
  CHECK(after.host == saved.host && after.user == saved.user && after.pass == saved.pass);
}

void testBrokerPasswordStaysWithItsBroker() {
  Device d;
  CHECK(d.post("/api/mqtt", kMqttForm).ok());
  const std::string blank = with(kMqttForm, "\"pass\":\"p\"", "\"pass\":\"\"");
  CHECK(d.post("/api/mqtt", blank).ok());
  CHECK(d.config.get().mqtt.pass == "p");  // left blank: kept
  const Reply moved = d.post("/api/mqtt", with(blank, "broker.lan", "other.lan"));
  CHECK(moved.ok() && moved.json["password_cleared"] == true);
  CHECK(d.config.get().mqtt.pass.empty());
}

void testRemoteStartNeedsTheDevicePassword() {
  Device d;
  const std::string allow = with(kMqttForm, "\"allow_remote_ignition\":false",
                                 "\"allow_remote_ignition\":true");
  CHECK(!d.post("/api/mqtt", allow).ok());
  CHECK(d.post("/api/mqtt", with(allow, "}", R"(,"device_password":"longenough"})")).ok());
  CHECK(d.config.get().mqtt.allowRemoteIgnition);
  const std::string elsewhere = with(allow, "broker.lan", "other.lan");
  CHECK(!d.post("/api/mqtt", elsewhere).ok());
  CHECK(!d.post("/api/mqtt", with(elsewhere, "}", R"(,"device_password":"wrong-one"})")).ok());
  CHECK(d.config.get().mqtt.host == "broker.lan");
}

void testTimeKeepsWhatIsNotSent() {
  Device d;
  CHECK(d.get("/api/status").json["time"]["tz_chosen"] == false);
  CHECK(d.post("/api/time", R"({"timezone":"GMT0","ntp_server":"ntp.lan"})").ok());
  CHECK(d.post("/api/time", R"({"timezone":"CET-1CEST,M3.5.0,M10.5.0/3"})").ok());
  CHECK(d.config.get().ntpServer == "ntp.lan");
  CHECK(std::string(getenv("TZ")) == "CET-1CEST,M3.5.0,M10.5.0/3");
  CHECK(d.get("/api/status").json["time"]["tz_chosen"] == true);
  CHECK(!d.post("/api/time", R"({"ntp_server":"x"})").ok());
  CHECK(!d.post("/api/time", R"({"tz":"GMT0"})").ok());
  CHECK(d.config.get().timezone == "CET-1CEST,M3.5.0,M10.5.0/3");
}

void testHostname() {
  Device d;
  CHECK(!d.post("/api/hostname", "{}").ok());
  const Reply r = d.post("/api/hostname", R"({"hostname":"stage-left"})");
  CHECK(r.ok() && r.json["hostname"] == "stage-left");
  Ask renamed;
  renamed.host = "stage-left.local";
  CHECK(d.get("/api/status", renamed).code == 200);
}

void testWifiRoutes() {
  Device d;
  CHECK(!d.post("/api/wifi/connect", R"({"ssid":"Home"})").ok());
  CHECK(!d.post("/api/wifi/connect", R"({"ssid":"","pass":""})").ok());
  CHECK(d.post("/api/wifi/connect", R"({"ssid":"Home","pass":"password"})").ok());
  CHECK(d.config.get().wifiSsid.empty());  // saved only once it has connected
  d.startFog();
  CHECK(d.get("/api/wifi/scan?force=1").json["busy"] == true);
  CHECK(d.post("/api/wifi/forget").error() == "fog is running");
  CHECK(!d.web.rebootPending());
  CHECK(d.post("/api/fog/stop").ok());
  d.run(3000);
  CHECK(d.post("/api/wifi/forget").ok());
  CHECK(d.web.rebootPending());
}

void testFailedSavesAreReported() {
  Device d;
  g_nvs.writesLeft = 0;
  CHECK(!d.post("/api/factory_reset").ok());
  CHECK(!d.post("/api/wifi/forget").ok() || d.config.get().wifiSsid.empty());
  CHECK(!d.post("/api/mqtt", kMqttForm).ok());
  CHECK(!d.post("/api/time", R"({"timezone":"GMT0"})").ok());
  CHECK(!d.post("/api/fog/limit", R"({"minutes":5})").ok());
  CHECK(!d.post("/api/machine/disconnect").ok());
}

void testSecretsAreNeverSent() {
  Device d;
  CHECK(d.post("/api/mqtt", with(kMqttForm, "\"pass\":\"p\"", "\"pass\":\"hunter2-broker\"")).ok());
  CHECK(d.config.setDevicePassword("hunter2-device"));
  CHECK(d.config.setWifi("Home", "hunter2-wifi"));
  for (const char* path : {"/api/config", "/api/status"}) {
    CHECK(d.get(path).text.find("hunter2") == std::string::npos);
  }
  CHECK(d.get("/api/config").json["mqtt"]["has_password"] == true);
}

// --- Out of memory -------------------------------------------------------------------

// Fail every allocation a request makes, one after the other: each must end in a
// normal answer, a 503 or a dropped connection, never in an exception that would
// restart the controller, and never in a truncated reply.
void testRunningOutOfMemoryNeverEscapes() {
  Device d;
  int unanswered = 0;
  for (const std::string path : {"/api/status", "/api/config", "/api/machines", "/app.js"}) {
    for (int n = 0; n < 200; ++n) {
      AsyncWebServerRequest r;
      fillRequest(r, HTTP_GET, path.c_str(), {});
      AsyncWebHandler* h = AsyncWebServer::instance->find(r);
      g_allocationsLeft = n;
      h->handleRequest(&r);
      g_allocationsLeft = -1;
      const bool ranOut = g_refusedAllocations > 0;
      g_refusedAllocations = 0;
      const Reply reply = readReply(r);
      if (reply.code == 200 && path != "/app.js") CHECK(!reply.json.isNull());
      CHECK(AsyncWebServerResponse::live == 0);
      CHECK(reply.code == 200 || reply.code == 503 || reply.code == 403 || reply.aborted);
      if (reply.code != 200) ++unanswered;
      if (!ranOut) break;
    }
  }
  CHECK(unanswered >= 5);
}

// ArduinoJson drops members instead of failing. A partial document must not be
// sent as if it were complete.
void testPartialDocumentsAreNotSent() {
  struct FullHeap : ArduinoJson::Allocator {
    void* allocate(size_t) override { return nullptr; }
    void deallocate(void*) override {}
    void* reallocate(void*, size_t) override { return nullptr; }
  } full;
  JsonDocument doc(&full);
  doc["host"] = "broker.lan";
  AsyncWebServerRequest r;
  fogger::runRoute(&r, [&] { fogger::sendDoc(&r, doc); });
  CHECK(r.code == 503);
}

// With hardly any memory left the web library itself could run out while sending the
// 503, so the connection is dropped, even if that allocation might just have worked.
void testShortOnMemoryDropsTheConnection() {
  Device d;
  ESP.largestBlock = 1000;
  AsyncWebServerRequest r;
  fogger::runRoute(&r, [] { throw std::bad_alloc(); });
  CHECK(r.aborted);
}

// --- Live status ----------------------------------------------------------------------

void testStatusPushes() {
  Device d;
  AsyncWebSocket& ws = *AsyncWebServer::instance->ws;
  const auto runFor = [&](uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10) {
      g_nowMs += 10;
      d.web.loop();
    }
  };
  AsyncWebSocketClient& page = ws.connect();
  CHECK(page.lastText.find("\"fw_build\":2612010000") != std::string::npos);
  runFor(10000);
  CHECK(page.pushes >= 9 && page.pushes <= 11);

  // The page never sends: whatever comes ends the connection, before the library's
  // parser sees it.
  AsyncWebSocketClient& talker = ws.connect();
  CHECK(talker.connection.data && !talker.connection.closed);
  if (talker.connection.data) talker.connection.data(nullptr, &talker.connection, nullptr, 1);
  CHECK(talker.connection.closed);
  ws.disconnect(talker);

  // One that stopped reading is dropped; the others go on.
  AsyncWebSocketClient& asleep = ws.connect();
  AsyncWebSocketClient& third = ws.connect();
  asleep.stalled = true;
  const int before = page.pushes;
  runFor(3000);
  CHECK(ws.count() == 2);
  CHECK(page.pushes - before >= 2 && third.pushes >= 2);

  // Four pages at most; a closed one makes room.
  ws.connect();
  AsyncWebSocketClient& fourth = ws.connect();
  CHECK(!fourth.closed);
  AsyncWebSocketClient& fifth = ws.connect();
  CHECK(fifth.closed && fifth.lastText.empty());
  ws.disconnect(fifth);
  ws.disconnect(page);
  AsyncWebSocketClient& next = ws.connect();
  runFor(2000);
  CHECK(!next.closed && next.pushes >= 1);
  AsyncWebServerRequest foreign;
  Ask evil;
  evil.origin = "http://evil.example";
  fillRequest(foreign, HTTP_GET, "/ws", evil);
  CHECK(!ws.accepts(&foreign));  // refused by the filter
}

void testHomeNetworkIsNotShownInSetupMode() {
  Device d(/*setupMode=*/true);
  Ask overSetup;
  overSetup.host = "192.168.4.1";
  overSetup.overSetupNetwork = true;
  d.wifi.tryConnect("SecretHomeName", "password");
  d.wifi.loop();
  CHECK(d.get("/api/status", overSetup).text.find("SecretHomeName") == std::string::npos);
}

void testEveryRouteIsListed() {
  Device d;
  size_t api = 0;
  for (const std::string& uri : AsyncWebServer::instance->apiPaths()) {
    bool listed = uri == "/api/ota";  // test_ota_route.cpp
    for (const Route& r : kRoutes) listed = listed || uri == r.path;
    if (!listed) std::printf("  not listed: %s\n", uri.c_str());
    CHECK(listed);
    ++api;
  }
  CHECK(api == sizeof(kRoutes) / sizeof(kRoutes[0]) + 1);
}

}  // namespace

int main() {
  testEveryRouteIsListed();
  testForeignRequestsAreRefusedEverywhere();
  testSetupNetworkAllowsOnlyItsList();
  testUnknownPathsAndOtherMethods();
  testPortalRedirectsForeignNames();
  testBodiesThatCouldOverflowAreRefused();
  testStartNeedsAFreshArm();
  testStopDisarms();
  testStopWithoutALinkIsQueued();
  testProgramFieldsAreChecked();
  testRunLimitIsStoredAndLive();
  testDensityAndFanNeedNumbers();
  testSwitchWhileAStopIsPending();
  testSelectChecksTheAddress();
  testPowerOffNeedsALink();
  testMqttFormMustBeComplete();
  testBrokerPasswordStaysWithItsBroker();
  testRemoteStartNeedsTheDevicePassword();
  testTimeKeepsWhatIsNotSent();
  testHostname();
  testWifiRoutes();
  testFailedSavesAreReported();
  testSecretsAreNeverSent();
  testRunningOutOfMemoryNeverEscapes();
  testPartialDocumentsAreNotSent();
  testShortOnMemoryDropsTheConnection();
  testStatusPushes();
  testHomeNetworkIsNotShownInSetupMode();
  runOtaRouteTests();
  return finishSuite("web route");
}
