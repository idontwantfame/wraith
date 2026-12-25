// test_ota_route.cpp — uploading firmware over HTTP (src/web_routes_ota.cpp and
// src/ota.cpp). In the stand-in, a signature is good when it starts with 'G'.
#include "ota_route_tests.h"
#include "web_client.h"

namespace {

using namespace sim;

constexpr char kSigned[] = "/api/ota?sig=Good";
constexpr uint32_t kNewer = 200;  // the test device's floor is 100

void testGoodImageIsInstalled() {
  Device d;
  const std::string image = firmwareImage(kNewer);
  Upload up(kSigned);
  up.piece(image.substr(0, 70), false);  // splits the build marker
  CHECK(d.ota.isActive());
  up.piece(image.substr(70), true);
  CHECK(up.finish().ok());
  CHECK(Update.bootable && Update.written == image.size());
  CHECK(d.web.rebootPending());
  // Staged: nothing may overwrite it before the restart.
  Upload second(kSigned);
  second.piece(image, true);
  CHECK(second.finish().code == 409);
  CHECK(Update.begins == 1);
}

void testBadImagesAreRefused() {
  const std::string old = firmwareImage(99), good = firmwareImage(kNewer);
  struct Case {
    const char* target;
    std::string image;
  };
  for (const Case& c : {Case{"/api/ota?sig=Bad", good}, Case{kSigned, old},
                        Case{kSigned, std::string(200, 'x')}, Case{kSigned, good + good}}) {
    Device d;
    Upload up(c.target);
    up.piece(c.image, true);
    const Reply r = up.finish();
    CHECK(!r.ok() && !r.error().empty());
    CHECK(!Update.bootable && !Update.running);
    CHECK(!d.web.rebootPending() && !d.ota.isActive());
  }
}

void testRefusedBeforeAnythingIsErased() {
  Device d;
  Ask noHeader, foreignHost, foreignOrigin;
  noHeader.xhr = false;
  foreignHost.host = "evil.example";
  foreignOrigin.origin = "http://evil.example";
  for (const Ask& how : {noHeader, foreignHost, foreignOrigin}) {
    Upload up(kSigned, how);
    up.piece(firmwareImage(kNewer), true);
    CHECK(!up.finish().ok());
  }
  Upload unsignedImage("/api/ota");
  unsignedImage.piece(firmwareImage(kNewer), true);
  CHECK(unsignedImage.finish().code == 400);
  CHECK(Update.begins == 0);
}

void testRefusedOverTheSetupNetwork() {
  Device d(/*setupMode=*/true);
  Ask overSetup;
  overSetup.host = "192.168.4.1";
  overSetup.overSetupNetwork = true;
  Upload up(kSigned, overSetup);
  up.piece(firmwareImage(kNewer), true);
  CHECK(!up.finish().ok());
  CHECK(Update.begins == 0);
}

void testRefusedWhileFogRunsOrAStopIsPending() {
  Device d;
  d.startFog();
  Upload during(kSigned);
  during.piece(firmwareImage(kNewer), true);
  CHECK(during.finish().code == 409);
  dropLink(/*stillReachable=*/false);
  d.run(500);
  Upload pending(kSigned);
  pending.piece(firmwareImage(kNewer), true);
  CHECK(pending.finish().code == 409);
  CHECK(Update.begins == 0);
}

void testNoFogCanStartDuringAnUpload() {
  Device d;
  CHECK(d.post("/api/fog/arm").ok());
  Upload up(kSigned);
  up.piece("first bytes", false);
  CHECK(d.post("/api/fog/start").error() == "an update is in progress");
  CHECK(!d.post("/api/fog/arm").ok());
  CHECK(!d.post("/api/program/start", R"({"on_sec":2,"off_sec":3,"repeats":2})").ok());
  up.disconnect();
  CHECK(!d.ota.isActive());
  CHECK(d.post("/api/fog/start").error() == "not armed");  // the old arm is used up
}

// Started with the machine's own button while the image was being written: don't
// restart, or nobody would be timing it.
void testFogStartedAtTheMachineEndsTheUpdate() {
  Device d;
  Upload up(kSigned);
  up.piece("first bytes", false);
  press(d.machine, true);
  d.run(2000);
  up.piece(firmwareImage(kNewer), true);
  CHECK(up.finish().code == 409);
  CHECK(!Update.bootable && !d.web.rebootPending());
}

void testOnlyOneUploadAtATime() {
  Device d;
  Upload first(kSigned), second(kSigned);
  first.piece(firmwareImage(kNewer).substr(0, 80), false);
  second.piece(firmwareImage(kNewer), true);
  CHECK(second.finish().code == 409);
  CHECK(d.ota.isActive());  // the first one is unharmed
  second.disconnect();
  CHECK(d.ota.isActive());
  first.piece(firmwareImage(kNewer).substr(80), true);
  CHECK(first.finish().ok());
}

void testSlowUploadIsCutOff() {
  Device d;
  Upload up(kSigned);
  up.piece("first bytes", false);
  g_nowMs += 181000;
  up.piece(firmwareImage(kNewer), true);
  CHECK(!up.finish().ok());
  CHECK(!d.ota.isActive() && !Update.bootable);
}

void testNoUpdateWhileTheLastOneIsOnTrial() {
  Device d;
  d.ota.setOnTrial(true);
  CHECK(d.get("/api/status").json["fw_confirmed"] == false);
  Upload up(kSigned);
  up.piece(firmwareImage(kNewer), true);
  const Reply r = up.finish();
  CHECK(r.code == 409 && r.error().find("try again in a minute") != std::string::npos);
  CHECK(Update.begins == 0);  // the previous firmware is still in the other slot
  d.ota.setOnTrial(false);
  CHECK(d.get("/api/status").json["fw_confirmed"] == true);
}

void testFailedFlashWriteIsReported() {
  Device d;
  Upload up(kSigned);
  up.piece("first bytes", false);
  Update.failWrite = true;
  up.piece(firmwareImage(kNewer), true);
  const Reply r = up.finish();
  CHECK(!r.ok() && r.error().find("flash error") != std::string::npos);
  CHECK(!d.web.rebootPending());
}

}  // namespace

void runOtaRouteTests() {
  testGoodImageIsInstalled();
  testBadImagesAreRefused();
  testRefusedBeforeAnythingIsErased();
  testRefusedOverTheSetupNetwork();
  testRefusedWhileFogRunsOrAStopIsPending();
  testNoFogCanStartDuringAnUpload();
  testFogStartedAtTheMachineEndsTheUpdate();
  testOnlyOneUploadAtATime();
  testSlowUploadIsCutOff();
  testNoUpdateWhileTheLastOneIsOnTrial();
  testFailedFlashWriteIsReported();
}
