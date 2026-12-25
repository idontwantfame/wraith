// web_routes_ota.cpp — firmware upload (multipart POST /api/ota?sig=...).
// See web_server.h; the update itself is ota.cpp.
#include <cstdlib>

#include "web_server.h"

namespace fogger {
namespace {

// Per-request upload state (one byte in req->_tempObject, freed with the request).
enum OtaState : uint8_t {
  kOwner = 1,        // this request owns the OTA session
  kRejected = 2,     // refused (access rules / busy session / out of memory)
  kNoSignature = 3,  // no ?sig= on an upload that needs one
  kFogBusy = 4,      // refused, or ended, because of fog / a program / a pending STOP
  kNotNow = 5,       // the updater refused to begin: lastError() says why
};

// Whole-upload cap for an OTA image, so a trickled upload can't hold the OTA
// session forever (a silent client is already cut by the server's 3 s rx
// timeout). Generous: with BLE scanning sharing the C3 radio a 1.7 MB image
// was measured at ~55 KB/s (~31 s), and a weaker link takes longer.
constexpr int32_t kMaxUploadMs = 180000;

uint8_t* otaState(AsyncWebServerRequest* req) { return static_cast<uint8_t*>(req->_tempObject); }

}  // namespace

// First bytes of a part: decide, before any flash erase, whether this request may
// update. Nothing can be answered here; sendOtaResult() does, from the state.
void WebServer::beginOta(AsyncWebServerRequest* req) {
  if (otaState(req) == nullptr) {
    req->_tempObject = malloc(1);
    if (otaState(req) == nullptr) return;  // out of memory: fail closed, never begin
    *otaState(req) = kRejected;
  }
  uint8_t& state = *otaState(req);
  if (state == kOwner) return;     // a later part of an upload that already ran
  if (otaReq_ != nullptr) return;  // another upload already owns the session
  // Same host + custom-header + same-origin checks as guardRequest.
  if (!hostAllowed(req->host()) || !req->hasHeader("X-Requested-With") ||
      !originMatchesHost(req)) {
    return;
  }
  if (setupNetworkUp()) return;  // never while the open setup network is up
  // An upload with no signature would only be refused at the end, so don't let it
  // erase the slot or hold the OTA session.
  if (deps_.ota->signatureRequired() && !req->hasParam("sig")) {
    state = kNoSignature;
    return;
  }
  // No OTA while fog runs: flash erases stall the CPU, and the reboot that
  // follows would stop the fog anyway.
  if (fogBusy()) {
    state = kFogBusy;
    return;
  }
  deps_.ota->abort();  // clear any abandoned session
  if (!deps_.ota->begin(0)) {
    state = kNotNow;
    return;
  }
  // From here isActive() refuses every start. One may have slipped in just before.
  if (fogBusy()) {
    deps_.ota->abort("fog started");
    state = kFogBusy;
    return;
  }
  otaReq_ = req;
  otaStartMs_ = millis();
  state = kOwner;
  req->onDisconnect([this, req] {
    if (otaReq_ != req) return;
    deps_.ota->abort();
    otaReq_ = nullptr;
  });
}

void WebServer::finishOta(AsyncWebServerRequest* req) {
  otaReq_ = nullptr;  // session done, whatever comes of it
  // Fog can still have been started at the machine itself: rebooting now would
  // leave it running with nobody timing it.
  if (fogBusy()) {
    deps_.ota->abort("fog is running");
    *otaState(req) = kFogBusy;
    return;
  }
  // Detached base64 signature travels as the ?sig= query parameter.
  if (req->hasParam("sig")) {
    deps_.ota->setSignatureB64(req->getParam("sig")->value().c_str());
  }
  // Set the reboot flag here (not only in the completion handler), so a client
  // that drops after the final chunk still reboots into the committed image
  // instead of leaving it staged behind the latch.
  if (deps_.ota->end()) rebootPending_ = true;
}

void WebServer::handleOtaChunk(AsyncWebServerRequest* req, size_t index, uint8_t* data,
                               size_t len, bool final) {
  if (index == 0) beginOta(req);
  if (otaReq_ != req) return;  // not the owning upload: ignore these bytes
  // Abort a trickled upload so it can't wedge the OTA session.
  if ((int32_t)(millis() - otaStartMs_) > kMaxUploadMs) {
    deps_.ota->abort("upload took too long");
    otaReq_ = nullptr;
    return;
  }
  deps_.ota->write(data, len);  // a short write aborts internally; end()
                                // then reports the failure honestly
  if (final) finishOta(req);
}

// Only the request that actually owned the OTA session reports a result; a
// rejected or non-owning upload (second part / concurrent) gets an error.
void WebServer::sendOtaResult(AsyncWebServerRequest* req) {
  switch (otaState(req) == nullptr ? static_cast<uint8_t>(kRejected) : *otaState(req)) {
    case kOwner: {
      const bool ok = deps_.ota->lastSucceeded();
      if (ok) rebootPending_ = true;
      sendResult(req, ok, deps_.ota->lastError());
      return;
    }
    case kNoSignature:
      sendError(req, 400, "signature required (upload the .sig too)");
      return;
    case kFogBusy:
      sendError(req, 409,
                "fog is running or a STOP is still pending; "
                "stop the fog / reconnect the machine before updating");
      return;
    case kNotNow:
      sendError(req, 409, deps_.ota->lastError());
      return;
    default:
      sendError(req, 409, "upload rejected or another update in progress");
  }
}

void WebServer::registerOtaRoute() {
  server_.on(
      "/api/ota", HTTP_POST,
      [this](AsyncWebServerRequest* req) { runRoute(req, [&] { sendOtaResult(req); }); },
      [this](AsyncWebServerRequest* req, const String&, size_t index, uint8_t* data, size_t len,
             bool final) {
        try {
          handleOtaChunk(req, index, data, len, final);
        } catch (const std::bad_alloc&) {
          log_w("web: out of memory during an update; giving it up");
          if (otaReq_ != req) return;
          deps_.ota->abort("out of memory");
          otaReq_ = nullptr;
        }
      });
}

}  // namespace fogger
