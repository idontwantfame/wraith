"use strict";

// settings.js: the Settings tab (machines, Wi-Fi, Home Assistant, time, firmware).
// Joined to app.js by the build, whose helpers ($, api, toast) it uses.

// --- machines ----------------------------------------------------------------
// Build a two-column <li> from untrusted text WITHOUT innerHTML (the machine
// name and SSID come from the radio and must never be parsed as HTML).
function listRow(primaryText, metaText, rightText) {
  const li = document.createElement("li");
  const left = document.createElement("span");
  left.textContent = primaryText;
  if (metaText) {
    const meta = document.createElement("div");
    meta.className = "meta";
    meta.textContent = metaText;
    left.appendChild(meta);
  }
  const right = document.createElement("span");
  right.className = "meta";
  right.textContent = rightText;
  li.appendChild(left);
  li.appendChild(right);
  return li;
}

function emptyRow(text) {
  const li = document.createElement("li");
  li.className = "meta";
  li.textContent = text;
  return li;
}

// Leave the current machine. While a STOP still has to reach it, the device refuses
// unless told to give that STOP up.
async function changeMachine(send, done) {
  let r = await send(false);
  if (r.stop_pending && confirm(
      "The current machine may still be fogging, and its STOP hasn't reached it yet. " +
      "Leave it anyway? Then only its own button stops it.")) {
    r = await send(true);
  }
  toastResult(r, done);
  loadMachines();
}

async function loadMachines() {
  const d = await api("/api/machines");
  const ul = $("machineList");
  if (!d.machines) {
    ul.replaceChildren(emptyRow("Couldn't load the machines (" + (d.error || "?") + ")"));
    return;
  }
  ul.replaceChildren();
  d.machines.forEach((m) => {
    const li = listRow(m.name || "(unnamed)", m.mac, (m.rssi ?? "") + " dBm");
    if (m.mac === d.target) li.classList.add("selected");
    li.addEventListener("click", async () => {
      await changeMachine((force) => api("/api/machine/select", "POST", { mac: m.mac, force }),
                          "Machine selected");
    });
    ul.appendChild(li);
  });
  if (!ul.children.length) ul.appendChild(emptyRow("No machines found yet…"));
}
$("btnMachineScan").addEventListener("click", loadMachines);
$("btnMachineDisconnect").addEventListener("click", async () => {
  if (!confirm("Disconnect and clear the bound machine?")) return;
  await changeMachine((force) => api("/api/machine/disconnect" + (force ? "?force=1" : ""), "POST"),
                      "Disconnected");
});
// One-way: nothing over BLE has switched the machine back on so far.
$("btnMachinePowerOff").addEventListener("click", async () => {
  if (!confirm("Power off the fog machine? Only its own button can switch it on again.")) return;
  const r = await api("/api/machine/power_off", "POST");
  toastResult(r, "Power-off queued; the machine should switch off within about 10 s", "Failed");
});

// --- wi-fi -------------------------------------------------------------------
// One bounded scan-poll chain at a time, and only while Settings is open: the
// device can report "scanning" for a while (e.g. mid-connect), and an unbounded
// poll per Settings visit would pile requests onto the device.
const kScanPollMs = 1500;
const kScanPollMax = 20; // ~30 s
let scanGen = 0;
async function scanWifi(force = false, gen = ++scanGen, polls = 0) {
  const d = await api("/api/wifi/scan" + (force ? "?force=1" : ""));
  if (gen !== scanGen) return; // superseded by a newer scan request
  const ul = $("wifiList");
  if (!d.networks) {
    ul.replaceChildren(emptyRow("Couldn't load the networks (" + (d.error || "?") + ")"));
    return;
  }
  if (d.busy && !d.networks.length) {
    // The device won't scan while fog runs (shared radio with the BLE link).
    ul.replaceChildren(emptyRow("Scanning paused while fog is running"));
    return;
  }
  if (d.scanning) {
    if (polls >= kScanPollMax || !$("tab-settings").classList.contains("active")) {
      ul.replaceChildren(emptyRow("Still scanning. Tap Scan to check again"));
      return;
    }
    ul.replaceChildren(emptyRow("Scanning… (may briefly drop the connection)"));
    setTimeout(() => scanWifi(false, gen, polls + 1), kScanPollMs);
    return;
  }
  ul.replaceChildren();
  d.networks.forEach((n) => {
    const li = listRow((n.ssid || "") + (n.secure ? " 🔒" : ""), "",
                       (n.rssi ?? "") + " dBm");
    li.addEventListener("click", () => ($("wifiSsid").value = n.ssid));
    ul.appendChild(li);
  });
  if (!ul.children.length) {
    ul.appendChild(emptyRow("No networks. Tap Scan, or type your SSID below"));
  }
}
$("btnWifiScan").addEventListener("click", () => scanWifi(true));
$("btnWifiConnect").addEventListener("click", async () => {
  const ssid = $("wifiSsid").value.trim();
  if (!ssid) return toast("Enter an SSID", true);
  const r = await api("/api/wifi/connect", "POST", { ssid, pass: $("wifiPass").value });
  toastResult(r, "Connecting; the device may change IP");
});
$("btnWifiForget").addEventListener("click", async () => {
  if (!confirm(
      "Forget the saved Wi-Fi and restart in setup mode?\n\n" +
      "Then join the open wraith-… network to choose a network again. " +
      "Other settings are kept.")) return;
  const r = await api("/api/wifi/forget", "POST");
  toastResult(r, "Restarting in setup mode: join the wraith-… network", "Failed");
});

$("faultDismiss").addEventListener("click", () => {
  setDismissedReport($("faultBanner").dataset.word || "");
  $("faultBanner").hidden = true;
});

// --- mqtt / home assistant ---------------------------------------------------
// Saves of stored settings (time limit, MQTT, hostname, time) stay disabled until the
// stored settings have loaded into it: saving a half-filled form would wipe
// stored values (an empty username also drops the saved MQTT password).
const kConfigSaveButtons = ["btnRunLimitSave", "btnMqttSave", "btnHostSave", "btnTimeSave"];
function setConfigSavesEnabled(on) {
  kConfigSaveButtons.forEach((id) => ($(id).disabled = !on));
}

// Show only the fields the chosen transport uses: the WebSocket path for ws /
// wss, the CA certificate + host-name option for the TLS ones.
const kTlsTransports = ["mqtts", "wss"];
const kWebSocketTransports = ["ws", "wss"];
function updateMqttTransportFields() {
  const t = $("mqttTransport").value;
  $("mqttPath").hidden = !kWebSocketTransports.includes(t);
  const tls = kTlsTransports.includes(t);
  ["mqttCa", "mqttClearCaRow", "mqttSkipCnRow"].forEach((id) => ($(id).hidden = !tls));
}
$("mqttTransport").addEventListener("change", () => {
  // Swap the well-known default port when moving between plain and TLS MQTT.
  const t = $("mqttTransport").value;
  const port = $("mqttPort");
  if (t === "mqtts" && port.value === "1883") port.value = "8883";
  if (t === "mqtt" && port.value === "8883") port.value = "1883";
  updateMqttTransportFields();
});

// Everything the forms below are filled from. A reply without all of it (the device
// ran out of memory, say) must not enable saving: the gaps would be saved too.
const kConfigFields = ["run_limit_min", "timezone", "ntp_server", "hostname",
                       "device_password_set", "mqtt"];
const kMqttFields = ["enabled", "host", "port", "transport", "path", "user", "base_topic",
                     "allow_remote_ignition", "has_password", "has_ca", "skip_hostname_check",
                     "tls_supported"];
function configComplete(c) {
  return kConfigFields.every((f) => c[f] !== undefined) &&
         kMqttFields.every((f) => c.mqtt[f] !== undefined);
}

let configLoads = 0;  // only the newest load may fill the form
let configLoading = false;
async function loadConfig() {
  const load = ++configLoads;
  configLoading = true;
  setConfigSavesEnabled(false);
  const c = await api("/api/config");
  if (load !== configLoads) return;
  configLoading = false;
  if (!configComplete(c)) {
    toast("Couldn't load settings" + (c.error ? " (" + c.error + ")" : "") +
          "; reopen Settings to retry", true);
    return;
  }
  $("mqttEnabled").checked = c.mqtt.enabled;
  $("mqttHost").value = c.mqtt.host || "";
  $("mqttPort").value = c.mqtt.port || 1883;
  $("mqttUser").value = c.mqtt.user || "";
  $("mqttTopic").value = c.mqtt.base_topic || "wraith";
  $("mqttIgnite").checked = c.mqtt.allow_remote_ignition;
  $("devicePass").placeholder = c.device_password_set
    ? "Device password (to allow remote START)"
    : "Choose a device password (8-64 characters), needed to allow remote START";
  if (!c.mqtt.tls_supported) {
    // This firmware build has no TLS (not enough RAM on this board): don't offer it.
    [...$("mqttTransport").options]
      .filter((o) => kTlsTransports.includes(o.value))
      .forEach((o) => o.remove());
  }
  $("mqttTransport").value = c.mqtt.transport || "mqtt";
  $("mqttPath").value = c.mqtt.path || "/mqtt";
  // The CA is never sent back either; say whether one is stored.
  $("mqttCa").value = "";
  $("mqttCa").placeholder = c.mqtt.has_ca
    ? "CA certificate saved (paste a new one to replace)"
    : "Broker CA certificate (PEM), required for TLS";
  $("mqttClearCa").checked = false;
  $("mqttSkipCn").checked = !!c.mqtt.skip_hostname_check;
  updateMqttTransportFields();
  // The password is never sent back; say plainly whether one is stored.
  $("mqttPass").value = "";
  $("mqttPass").placeholder = c.mqtt.has_password
    ? "Password saved (leave blank to keep)"
    : "Password (none saved)";
  $("runLimit").value = c.run_limit_min;
  $("tz").value = c.timezone;
  $("ntp").value = c.ntp_server;
  $("hostname").value = c.hostname;
  setConfigSavesEnabled(true);
}
$("btnRunLimitSave").addEventListener("click", async () => {
  const r = await api("/api/fog/limit", "POST", { minutes: Number($("runLimit").value) });
  toastResult(r, "Time limit saved");
});
$("btnHostSave").addEventListener("click", async () => {
  const r = await api("/api/hostname", "POST", { hostname: $("hostname").value.trim() });
  if (!r.ok) return toastResult(r);
  // The device only accepts its CURRENT name as a Host, so a page opened via the
  // old <name>.local must move to the new one (after mDNS re-registers).
  const here = location.hostname.toLowerCase();
  const next = (r.hostname || "") + ".local";
  // Only follow a well-formed label (the server sanitises to this too), so a
  // tampered response can't navigate the page off-device.
  const validLabel = /^[a-z0-9-]{1,32}$/.test(r.hostname || "");
  if (validLabel && here.endsWith(".local") && here !== next) {
    toast("Hostname saved; moving to " + next);
    setTimeout(() => (location.href = "http://" + next + "/"), 1500);
    return;
  }
  toast("Hostname saved");
  setTimeout(() => api("/api/status").then(renderStatus), 500);
});
$("btnTimeSave").addEventListener("click", async () => {
  const body = {
    timezone: $("tz").value.trim() || "GMT0",
    ntp_server: $("ntp").value.trim() || "pool.ntp.org",
  };
  const r = await api("/api/time", "POST", body);
  toastResult(r, "Time settings saved");
});

// Set the device to this browser's time zone (timezone.js). Only that field of the
// form changes: anything else typed there stays.
async function useBrowserTimezone() {
  const zone = browserTimezone();
  const r = await api("/api/time", "POST", { timezone: zone.tz });
  if (r.ok) {
    $("tz").value = zone.tz;
    if (configLoading) loadConfig();  // the answer on its way may hold the old zone
  }
  toastResult(r, zone.exact
    ? "Time zone set: " + zone.tz
    : "Time zone set, without its clock changes: set it again when the clocks change");
}
$("btnTzBrowser").addEventListener("click", useBrowserTimezone);

// Nobody has chosen a time zone on this device yet: use this browser's, once.
let timezoneOffered = false;
function offerTimezoneOnce() {
  if (timezoneOffered) return;
  timezoneOffered = true;
  useBrowserTimezone();
}
$("btnMqttSave").addEventListener("click", async () => {
  const body = {
    enabled: $("mqttEnabled").checked,
    host: $("mqttHost").value.trim(),
    port: Number($("mqttPort").value) || 1883,
    user: $("mqttUser").value,
    pass: $("mqttPass").value,
    base_topic: $("mqttTopic").value.trim() || "wraith",
    allow_remote_ignition: $("mqttIgnite").checked,
    transport: $("mqttTransport").value,
    path: $("mqttPath").value.trim() || "/mqtt",
    ca_pem: $("mqttCa").value.trim(), // blank = keep the saved CA
    clear_ca: $("mqttClearCa").checked,
    skip_hostname_check: $("mqttSkipCn").checked,
    // Only checked when allowing remote START (or changing broker while it is
    // allowed). With none set yet, the one typed here becomes the device password.
    device_password: $("devicePass").value,
  };
  const r = await api("/api/mqtt", "POST", body);
  $("devicePass").value = "";
  if (r.ok && r.password_cleared) {
    // Host or user changed, or TLS was dropped or its trust relaxed, with the
    // password left blank: the old password was deliberately not carried over.
    toast("Saved, rebooting. The stored password was cleared (host, user or TLS changed): re-enter it", true);
  } else {
    toastResult(r, "Saved, rebooting…"); // the device reboots itself to apply
  }
});

// --- OTA (with progress) -----------------------------------------------------
async function readText(file) {
  return file ? (await file.text()).replace(/\s+/g, "") : "";
}
$("otaForm").addEventListener("submit", async (e) => {
  e.preventDefault();
  const file = $("otaFile").files[0];
  if (!file) return toast("Choose a .bin file", true);
  const sig = await readText($("otaSig").files[0]);
  const url = "/api/ota" + (sig ? "?sig=" + encodeURIComponent(sig) : "");
  const fd = new FormData();
  fd.append("firmware", file);
  const prog = $("otaProgress");
  prog.hidden = false;
  const xhr = new XMLHttpRequest();
  xhr.open("POST", url);
  // Required by the server on every mutation (CSRF guard), uploads included.
  xhr.setRequestHeader("X-Requested-With", "fogger");
  xhr.upload.onprogress = (ev) => {
    if (ev.lengthComputable) prog.value = (ev.loaded / ev.total) * 100;
  };
  xhr.onload = () => {
    const ok = xhr.status === 200;
    let msg = ok ? "Flashed, rebooting…" : "Update failed";
    try {
      const r = JSON.parse(xhr.responseText);
      if (!r.ok && r.error) msg = "Update failed: " + r.error;
    } catch (_) {}
    toast(msg, !ok);
  };
  xhr.onerror = () => toast("Upload error", true);
  xhr.send(fd);
});

// --- maintenance -------------------------------------------------------------
$("btnReboot").addEventListener("click", async () => {
  if (!confirm("Reboot the controller?")) return;
  toastResult(await api("/api/reboot", "POST"), "Rebooting…", "Not rebooting");
});
$("btnFactory").addEventListener("click", async () => {
  if (!confirm("Erase all settings and reboot?")) return;
  toastResult(await api("/api/factory_reset", "POST"), "Factory reset, rebooting…",
              "Nothing was erased");
});
