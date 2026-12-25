"use strict";

// app.js: status, fog control and programs. The build joins timezone.js, this file and
// settings.js into one /app.js (tools/web_assets.py), so they share their names.

// --- small helpers ----------------------------------------------------------
const $ = (id) => document.getElementById(id);

async function api(path, method = "GET", body) {
  // X-Requested-With is required by the server on every state-changing route; a
  // cross-site page cannot set it, so it (with the Host/Origin check) blocks CSRF
  // and DNS-rebinding against this unauthenticated LAN surface.
  // A request that hangs (device rebooting or out of memory) is abandoned, so it
  // stops holding one of the controller's few connections.
  const abort = new AbortController();
  const timer = setTimeout(() => abort.abort(), kApiTimeoutMs);
  const opt = { method, headers: { "X-Requested-With": "fogger" }, signal: abort.signal };
  if (body !== undefined) {
    opt.headers["Content-Type"] = "application/json";
    opt.body = JSON.stringify(body);
  }
  // `unsure`: the device may have done it all the same (only its answer was lost).
  try {
    const res = await fetch(path, opt);
    try {
      const reply = await res.json();
      return res.status === 503 ? { ...reply, unsure: true } : reply;
    } catch (e) {
      if (abort.signal.aborted) throw e;  // the time limit covers the body too
      return { ok: false, unsure: true, error: "unreadable reply (HTTP " + res.status + ")" };
    }
  } catch (_) {
    // Device rebooting / dropped off Wi-Fi: surface as a normal rejection so
    // every caller can toast it, and no fetch leaks an unhandled rejection.
    return { ok: false, unsure: true, error: "network" };
  } finally {
    clearTimeout(timer);
  }
}
const kApiTimeoutMs = 10000;

// The usual answer to a button: what was done, or why not.
function toastResult(r, done, failed = "Rejected") {
  const reason = r.error || "?";
  const problem = r.unsure ? `No clear answer (${reason}): it may have worked or not`
                           : failed + ": " + reason;
  toast(r.ok ? done : problem, !r.ok);
}

let toastTimer;
function toast(msg, isErr = false) {
  const t = $("toast");
  t.classList.toggle("err", isErr);
  t.hidden = false;  // before the text: screen readers announce a change they can see
  t.textContent = msg;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (t.hidden = true), isErr ? 6000 : 2600); // errors linger
}

// A moment, to ask later how long ago it was. Date.now() jumps when the clock is set,
// and performance.now() can stand still while a phone sleeps, so the longer one counts.
function moment() {
  return { mono: performance.now(), wall: Date.now() };
}
function msSince(m) {
  return Math.max(performance.now() - m.mono, Date.now() - m.wall);
}

// True while this page is used over Wraith's open setup network, where the device
// allows only the status, choosing Wi-Fi and STOP (set from the status in
// renderStatus).
let setupMode = false;

// --- tabs --------------------------------------------------------------------
function activateTab(name) {
  document.querySelectorAll(".tab").forEach((b) =>
    b.classList.toggle("active", b.dataset.tab === name)
  );
  document.querySelectorAll(".panel").forEach((p) => p.classList.remove("active"));
  const panel = $("tab-" + name);
  if (panel) panel.classList.add("active");
  if (name === "settings") {
    if (setupMode) {
      scanWifi();  // the saved settings and the rest are refused here anyway
      return;
    }
    // Settings first, then the lists: a Wi-Fi scan can stall the device's HTTP
    // replies for seconds, and the form must be filled before anything can be
    // saved from it. The machine list is a cheap read of the BLE scan cache.
    loadConfig().then(loadMachines).then(() => scanWifi());
  }
}
document.querySelectorAll(".tab").forEach((btn) =>
  btn.addEventListener("click", () => activateTab(btn.dataset.tab))
);

// --- live status (WebSocket + polling fallback) ------------------------------
let ws = null;
let wsOk = false;
let dragging = false;
// After a slider is released we POST the new value, but the device keeps
// reporting the OLD value for a frame or two until it applies. Hold the shown
// value until the device confirms it (or a grace timeout) so an in-flight status
// frame can't briefly snap the slider back to the previous value.
const sliderPending = {};
const kSliderGraceMs = 3000;

// Reconnects and fallback polling back off while the device keeps failing (2 s,
// doubling to 30 s, with jitter), and polling is one request at a time. Fixed
// 2 s retries from every open page buried a just-rebooted or low-memory
// controller under connections it had no memory for, and kept it there.
const kRetryMinMs = 2000;
const kRetryMaxMs = 30000;
const kWsStableMs = 10000;  // open this long before the back-off resets
let wsRetryMs = kRetryMinMs;
let wsRetryTimer = null;  // set while waiting to connect again
let wsOpenedAt = null;

function withJitter(ms) {
  return ms + Math.random() * 0.3 * ms;
}

function scheduleWsRetry() {
  wsRetryTimer = setTimeout(connectWs, withJitter(wsRetryMs));
  wsRetryMs = Math.min(wsRetryMs * 2, kRetryMaxMs);
}

function connectWs() {
  wsRetryTimer = null;
  try {
    ws = new WebSocket(`ws://${location.host}/ws`);
  } catch (_) {
    scheduleWsRetry();
    return;
  }
  ws.onopen = () => {
    wsOk = true;
    wsOpenedAt = moment();
    socketHeardAt = wsOpenedAt;
  };
  ws.onclose = () => {
    wsOk = false;
    // A socket the device keeps closing right away doesn't reset the back-off.
    if (wsOpenedAt && msSince(wsOpenedAt) >= kWsStableMs) wsRetryMs = kRetryMinMs;
    wsOpenedAt = null;
    scheduleWsRetry();
  };
  ws.onmessage = (e) => {
    socketHeardAt = moment();
    try {
      renderStatus(JSON.parse(e.data));
    } catch (_) {}
  };
}

// The device sends a status every second. When none arrives, the last one must not
// stay on screen as if it were live: "Off" could be a machine that is fogging.
const kOfflineMs = 5000;
const kDeadSocketMs = 15000;  // longer: a Wi-Fi scan can hold replies up for ~10 s
const kStopFailedMs = 5000;   // a failed STOP is shown at least this long
let statusAt = moment();
let socketHeardAt = statusAt;
let offline = false;
let stopPending = false;
let stopFailedAt = null;  // until a STOP gets through or fog is seen to be off

function alertMessage() {
  if (offline) return "Controller offline. To stop fog, use the machine's own button.";
  if (stopFailedAt) return "STOP failed. To stop fog, use the machine's own button.";
  if (stopPending) {
    return "STOP is waiting for the machine to reconnect. To stop fog now, use its own button.";
  }
  return "";
}

// Written only when it changes, or screen readers would repeat it every second.
function showAlert() {
  const text = alertMessage();
  if ($("alertText").textContent === text) return;
  $("alertBanner").hidden = !text;
  $("alertText").textContent = text;
}

function showOffline() {
  if (offline) return;
  offline = true;
  $("linkText").textContent = "Controller offline";
  $("linkPill").className = "pill pill-warn";
  setSignal("sigBle", 0, BLE_BAR_DBM, "Machine signal", "unknown");
  setSignal("sigWifi", 0, WIFI_BAR_DBM, "Wi-Fi signal", "unknown");
  setStat("sFog", "unknown", "");
  setStat("sBatt", "…", "");
  for (const id of ["progState", "wifiState", "wifiIp", "curTarget", "mqttState", "devTime"]) {
    $(id).textContent = "unknown";
  }
  for (const id of ["clock", "densityOut", "fanOut"]) $(id).textContent = "…";
  $("progEnded").hidden = true;
  $("faultBanner").hidden = true;
  fogRunning = false;
  if (!startArm.armed()) startArm.reset();
  showAlert();
}

// A connection can die without either end noticing (a phone that changed
// networks): give it up, so that polling and a new one take over.
function dropDeadSocket() {
  const dead = ws;
  dead.onopen = dead.onclose = dead.onmessage = null;
  dead.close();
  wsOk = false;
  scheduleWsRetry();
}

function checkLive() {
  if (msSince(statusAt) >= kOfflineMs) showOffline();
  if (wsOk && msSince(socketHeardAt) >= kDeadSocketMs) dropDeadSocket();
}
setInterval(checkLive, 1000);

// Back in view (a phone that slept): check at once, and don't sit out a long back-off.
document.addEventListener("visibilitychange", () => {
  if (document.hidden) return;
  checkLive();
  if (wsRetryTimer === null) return;
  clearTimeout(wsRetryTimer);
  wsRetryMs = kRetryMinMs;
  connectWs();
});

let pollDelayMs = kRetryMinMs;
async function pollStatus() {
  if (!wsOk) {
    const d = await api("/api/status");
    if (d && d.ble) {
      try {
        renderStatus(d);
      } catch (_) {}
      pollDelayMs = kRetryMinMs;
    } else {
      pollDelayMs = Math.min(pollDelayMs * 2, kRetryMaxMs);
    }
  }
  setTimeout(pollStatus, wsOk ? kRetryMinMs : withJitter(pollDelayMs));
}
setTimeout(pollStatus, kRetryMinMs);

function setStat(id, text, cls) {
  const el = $(id);
  el.textContent = text;
  el.className = "stat-val" + (cls ? " " + cls : "");
}

// Machine report bits (status bytes 10..11), decoded from the machine's firmware
// (docs/PROTOCOL.md). `fault`: the machine refuses or stops fog for it.
const REPORT_BITS = [
  { bit: 0x0001, text: "low battery", fault: true },
  { bit: 0x0002, text: "battery reading invalid", fault: true },
  { bit: 0x0004, text: "short circuit / over-current", fault: true },
  { bit: 0x0008, text: "oil tank missing", fault: true },
  { bit: 0x0020, text: "overheating", fault: true },
  { bit: 0x0080, text: "battery imbalance", fault: true },
  { bit: 0x0100, text: "dry burn (oil empty?)", fault: true },
  { bit: 0x0200, text: "oil tank connected", fault: false },
  { bit: 0x0400, text: "oil tank not recognised", fault: true },
];

// Describe a report word, e.g. "0x0208" -> { text, fault }.
function describeReport(hex) {
  const word = parseInt(hex, 16) || 0;
  const parts = [];
  let fault = false;
  let known = 0;
  for (const r of REPORT_BITS) {
    if (word & r.bit) {
      parts.push(r.text);
      fault = fault || r.fault;
      known |= r.bit;
    }
  }
  const unknown = word & ~known;
  if (unknown) parts.push("unknown event 0x" + unknown.toString(16).padStart(4, "0"));
  return { text: parts.join("; "), fault };
}

// Why the last program ended (program.last_stop), when worth saying.
const PROGRAM_ENDED = {
  completed: "Last program completed.",
  "machine stopped": "Last program ended: the machine stopped fog (its button or protection).",
  "machine did not start": "Last program ended: the machine did not start a pulse.",
  "link lost": "Last program ended: the machine link was lost.",
  "runtime cap": "Last program ended at the 2-hour limit.",
  "powered off": "Last program ended: the machine was powered off.",
};

// The report word the user hid with ×; it stays hidden until the word changes.
// Per browser; storage can be unavailable (private mode), so failures are fine.
const kDismissedReportKey = "wraith.dismissedReport";
let dismissedReport = "";
try {
  dismissedReport = localStorage.getItem(kDismissedReportKey) || "";
} catch (e) {
  /* no storage: a dismissal lasts until the page reloads */
}
function setDismissedReport(word) {
  dismissedReport = word;
  try {
    if (word) localStorage.setItem(kDismissedReportKey, word);
    else localStorage.removeItem(kDismissedReportKey);
  } catch (e) {
    /* see above */
  }
}

// Signal as 0-4 bars from dBm (a percentage would suggest precision there
// isn't). Each list holds the minimum dBm for 4, 3, 2 and 1 bars.
const WIFI_BAR_DBM = [-60, -67, -75, -85];
const BLE_BAR_DBM = [-65, -75, -85, -95];

function signalBars(rssi, minDbm) {
  if (!rssi) return 0;
  const i = minDbm.findIndex((m) => rssi >= m);
  return i < 0 ? 0 : 4 - i;
}

// rssi 0 means "no signal to show"; `idle` is then the tooltip.
function setSignal(id, rssi, minDbm, label, idle) {
  const el = $(id);
  el.className = "sig lvl-" + signalBars(rssi, minDbm);
  el.title = rssi ? `${label}: ${rssi} dBm` : `${label}: ${idle}`;
  el.setAttribute("aria-label", el.title);
}

// "On", plus the time until the run limit stops it (m:ss). A program shows its
// own countdown, and its pulses are too short for the limit to matter.
function fogOnText(d) {
  const left = d.ble.run_left_s;
  if (!left || (d.program && d.program.running)) return "On";
  return `On · ${Math.floor(left / 60)}:${String(left % 60).padStart(2, "0")}`;
}

function renderStatus(d) {
  if (!d || !d.ble) return;
  const b = d.ble;
  statusAt = moment();
  offline = false;
  stopPending = Boolean(b.stop_pending);
  const fogOff = b.valid && !b.fogging;
  if (stopFailedAt && fogOff && msSince(stopFailedAt) >= kStopFailedMs) stopFailedAt = null;
  showAlert();

  $("linkText").textContent = b.connected ? "BLE live" : "BLE " + b.link;
  $("linkPill").className = "pill " + (b.connected ? "pill-ok" : "pill-warn");
  setSignal("sigBle", b.connected ? b.rssi : 0, BLE_BAR_DBM, "Machine signal", "not connected");
  if (d.wifi) {
    const joined = Boolean(d.wifi.bssid);  // set only while joined to a network
    setSignal("sigWifi", joined ? d.wifi.rssi : 0, WIFI_BAR_DBM, "Wi-Fi signal",
              d.wifi.portal ? "setup access point" : "not connected");
  }

  setStat("sFog", b.valid ? (b.fogging ? fogOnText(d) : "Off") : "…", b.fogging ? "on" : "");
  // Reflect running state on the START button (unless the user is mid-arm).
  // Fog started elsewhere (a program or another client) while the user was mid-arm:
  // drop the arm too, so a stale "CONFIRM START" can't swallow the next tap.
  fogRunning = b.valid && b.fogging;
  if (fogRunning || !startArm.armed()) startArm.reset();
  // Battery: the lower cell, with a ⚡ when the charger is connected.
  const bolt = b.charger ? " ⚡" : "";
  const battCls = !b.valid ? "" : b.charger ? "on" : b.batt_min < 20 ? "bad" : "";
  // Two packs; show both (the lower one is the limiter), bolt while charging.
  setStat("sBatt", b.valid ? b.batt_a + " / " + b.batt_b + "%" + bolt : "…", battCls);
  // Machine report (status bytes 10..11): the machine latches its last events
  // there (not live state), and not every value is a fault. Amber for events
  // such as "oil tank connected", red when the machine refuses or stops fog.
  // The × hides the current word (in this browser) until the word changes.
  const fb = $("faultBanner");
  if (b.valid && dismissedReport && b.fault !== dismissedReport) {
    setDismissedReport("");  // a new report: show it again
  }
  if (b.valid && b.fault && b.fault !== "0x0000" && b.fault !== dismissedReport) {
    const r = describeReport(b.fault);
    $("faultText").textContent = "Last machine report " + b.fault + ": " + r.text;
    fb.dataset.word = b.fault;
    fb.classList.toggle("alarm", r.fault);
    fb.hidden = false;
  } else {
    fb.hidden = true;
  }

  if (!dragging && b.valid) {
    if (b.density) applySlider("density", "densityOut", densToPct(b.density), (v) => v + "%");
    if (b.fan) applySlider("fan", "fanOut", b.fan, (v) => v + "%");
  }
  $("curTarget").textContent =
    (b.target || "none") + (b.connected && b.rssi ? ` · ${b.rssi} dBm` : "");

  if (d.wifi) {
    const w = d.wifi;
    // With several access points on one SSID, show which one we joined.
    const ap = w.bssid ? ` · AP ${w.bssid} ch ${w.channel} · ${w.rssi} dBm` : "";
    $("wifiState").textContent = w.mode + (w.portal ? " (portal)" : "") + ap;
    $("wifiIp").textContent = d.wifi.ip || "…";
    if (w.host) {
      $("curHost").textContent = "http://" + w.host + ".local";
      $("setupHost").textContent = "http://" + w.host + ".local";
    }
    setupMode = Boolean(w.ap_ip) && location.hostname === w.ap_ip;
    $("setupNotice").hidden = !setupMode;
  }

  if (d.program) {
    const p = d.program;
    $("progState").textContent = programText(p);
    // Why the last program ended, on its own line (not while one is running).
    const ended = $("progEnded");
    ended.textContent = PROGRAM_ENDED[p.last_stop] || "";
    ended.hidden = p.running || !ended.textContent;
  }

  if (d.mqtt) {
    const m = d.mqtt;
    $("mqttState").textContent = !m.enabled
      ? "disabled"
      : m.connected
        ? "connected"
        : "not connected" + (m.error ? " (" + m.error + ")" : "");
  }

  if (d.time) {
    $("clock").textContent = d.time.synced ? d.time.local : "no time";
    $("devTime").textContent = d.time.synced
      ? d.time.local + " (" + (d.time.tz || "") + ")"
      : "not synced yet";
    if (d.time.tz_chosen === false && !setupMode && !(d.wifi && d.wifi.portal)) {
      offerTimezoneOnce();
    }
  }
  if (d.fw_build) {
    $("fwState").textContent = "Installed build: " + d.fw_build +
      (d.fw_confirmed === false
        ? ". It is new and still being checked: keep Wraith powered for a minute, or the " +
          "previous version comes back."
        : "");
  }
}

function programText(p) {
  if (!p.running) return "idle";
  const left = Math.ceil(p.phase_remaining_ms / 1000) + "s";
  // Fog was on when the program started: it goes off first, so that every pulse is
  // a whole one.
  if (p.cycle === 0) return "stopping fog first · " + left;
  return `${p.phase} · pulse ${p.cycle}${p.repeats ? "/" + p.repeats : ""} · ${left}`;
}

// --- fog control (two-tap arm for START) ------------------------------------
let fogRunning = false;

// A button whose first tap arms it and whose second one confirms. The second tap of
// an accidental double tap comes too soon to count, and Enter held down is one tap.
const kArmMs = 4000;
const kDoubleTapMs = 400;
function twoTapButton(id, idleText) {
  const button = $(id);
  let armedAt = null;
  let timer;
  const reset = () => {
    armedAt = null;
    clearTimeout(timer);
    button.classList.remove("armed");
    button.textContent = idleText();
  };
  // True when this tap confirms.
  const tap = () => {
    if (armedAt === null) {
      armedAt = moment();
      button.classList.add("armed");
      button.textContent = "CONFIRM START";
      timer = setTimeout(reset, kArmMs);
      return false;
    }
    if (performance.now() - armedAt.mono < kDoubleTapMs) return false;
    const confirmed = msSince(armedAt) <= kArmMs;  // timers stand still while asleep
    reset();
    return confirmed;
  };
  button.addEventListener("keydown", (e) => {
    if (e.repeat) e.preventDefault();
  });
  return { tap, reset, armed: () => armedAt !== null };
}
const startArm = twoTapButton("btnStart", () => {
  $("btnStart").classList.toggle("running", fogRunning);
  return fogRunning ? "RUNNING" : "START FOG";
});
const programArm = twoTapButton("btnProgStart", () => "START PROGRAM");

// Counts STOP taps, so that a start confirmed before one is never sent after it.
let stopTaps = 0;

// Server-enforced arm: arm, then start within the server's window.
async function startFog(path, body, done) {
  const tapsBefore = stopTaps;
  const a = await api("/api/fog/arm", "POST");
  if (stopTaps !== tapsBefore) return;
  if (!a.ok) return toastResult(a);
  const r = await api(path, "POST", body);
  if (stopTaps === tapsBefore) toastResult(r, done);
}

async function stopFog(path, done) {
  ++stopTaps;
  startArm.reset();
  programArm.reset();
  const r = await api(path, "POST");
  stopFailedAt = r.ok ? null : moment();
  if (r.queued) stopPending = true;
  showAlert();
  if (!r.ok) {
    toast("STOP failed (" + (r.error || "?") + "): use the machine's own button", true);
  } else if (r.queued) {
    toast("The machine isn't connected: STOP goes out when it reconnects. " +
          "To stop fog now, use its own button.", true);
  } else {
    toast(done);
  }
}

$("btnStart").addEventListener("click", async () => {
  if (fogRunning) return;  // already running; use STOP, don't re-arm start
  if (startArm.tap()) await startFog("/api/fog/start", undefined, "Fog starting");
});
$("btnStop").addEventListener("click", () => stopFog("/api/fog/stop", "Stop sent"));

// --- sliders (commit on release) --------------------------------------------
// Update a slider from status, unless a just-committed value is still pending:
// hold the shown value until the device reports it (within tolerance) or the
// grace window elapses, so telemetry lag can't bounce the slider back.
function applySlider(id, outId, reportedVal, fmt) {
  const p = sliderPending[id];
  if (p) {
    if (Math.abs(reportedVal - p.v) <= 1 || performance.now() > p.until) {
      delete sliderPending[id];  // confirmed, or grace expired -> resume syncing
    } else {
      return;  // keep showing the committed value
    }
  }
  $(id).value = reportedVal;
  $(outId).textContent = fmt(reportedVal);
}

function wireSlider(id, outId, path, toValue = (v) => v, fmt = (v) => String(v)) {
  const el = $(id);
  const out = $(outId);
  // One request in flight at a time, always followed by the newest value: replies
  // on different connections can finish in any order, so two at once could leave
  // the device on the older one. (The firmware also keeps only the latest value.)
  let queued = null;  // {v, released}: the newest value not sent yet, or null
  let sending = false;

  async function flush() {
    if (sending) return;
    sending = true;
    try {
      while (queued !== null) {
        const { v, released } = queued;
        queued = null;
        const r = await api(path, "POST", { value: toValue(v) });
        // Only the value the slider was released on reports back; the ones sent
        // while dragging would bury the page in messages.
        if (!released || queued !== null) continue;
        if (r.ok) {
          sliderPending[id] = { v, until: performance.now() + kSliderGraceMs };
        } else {
          delete sliderPending[id];  // rejected: let status revert
          toastResult(r);
        }
      }
    } finally {
      sending = false;
    }
  }

  // `dragging` freezes status-sync for the sliders; clear it whenever the gesture
  // ends, including a tap with no value change or a cancelled/blurred gesture, so
  // a stuck flag can't silently stop both sliders from syncing. The real anti-
  // snap-back guard is sliderPending (set on change), not this flag.
  const endDrag = () => (dragging = false);
  el.addEventListener("pointerdown", () => (dragging = true));
  el.addEventListener("pointerup", endDrag);
  el.addEventListener("pointercancel", endDrag);
  el.addEventListener("blur", endDrag);

  el.addEventListener("input", () => {
    const v = Number(el.value);
    out.textContent = fmt(v);
    queued = { v, released: false };
    flush();
  });
  el.addEventListener("change", () => {
    dragging = false;
    const v = Number(el.value);
    sliderPending[id] = { v, until: performance.now() + kApiTimeoutMs };  // until it is answered
    queued = { v, released: true };
    flush();
  });
}
// Density is shown as 0-100% but the wire protocol wants 8000-40000.
const densToPct = (d) => Math.max(0, Math.min(100, Math.round((d - 8000) / 320)));
const pctToDens = (p) => Math.round(8000 + p * 320);
wireSlider("density", "densityOut", "/api/density", pctToDens, (p) => p + "%");
wireSlider("fan", "fanOut", "/api/fan", (v) => v, (v) => v + "%");

// --- modes / timer program ---------------------------------------------------
document.querySelectorAll(".chip").forEach((chip) => {
  chip.addEventListener("click", () => {
    $("progOn").value = chip.dataset.on;
    $("progOff").value = chip.dataset.off;
    $("progRep").value = chip.dataset.rep;
  });
});
// Repeats must be explicit: a blank field must not silently mean 0 (= run until
// stopped / the 2 h cap).
function readRepeats() {
  const raw = $("progRep").value.trim();
  const n = raw === "" ? NaN : Number(raw);
  return Number.isInteger(n) && n >= 0 ? n : null;
}
$("btnProgStart").addEventListener("click", async () => {
  if (readRepeats() === null) {
    programArm.reset();
    return toast("Set Repeats (0 = until stopped)", true);
  }
  if (!programArm.tap()) return;
  // A program ignites fog, so it needs the server-side arm first.
  await startFog("/api/program/start", {
    on_sec: Number($("progOn").value) || 5,
    off_sec: Number($("progOff").value) || 5,
    repeats: readRepeats(),
  }, "Program running");
});
$("btnProgStop").addEventListener("click", () => stopFog("/api/program/stop", "Program stopped"));

// --- boot --------------------------------------------------------------------
connectWs();
api("/api/status")
  .then((d) => {
    renderStatus(d);
    // If Wi-Fi isn't set up yet (portal mode), land on Settings for onboarding.
    if (d && d.wifi && d.wifi.portal) activateTab("settings");
  })
  .catch(() => {});
