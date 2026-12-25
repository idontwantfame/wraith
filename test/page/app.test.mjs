// app.test.mjs: the web page's behaviour, on the stand-in page in harness.mjs.
// Run: node --test test/page/*.test.mjs
import assert from "node:assert/strict";
import { test } from "node:test";

import { deviceConfig, missingIds, openPage, settle } from "./harness.mjs";

const refuse = (error, more = {}) => ({ status: 400, body: { ok: false, error, ...more } });
const confirmStart = async (page, id = "btnStart") => {
  page.el(id).click();
  await page.wait(1000);
  page.el(id).click();
};

test("every element the scripts use is in the page", () => {
  assert.deepEqual(missingIds(), []);
});

// --- start and stop ---

test("starting takes two separate taps", async () => {
  const page = await openPage();
  await confirmStart(page);
  await page.wait(10);
  assert.deepEqual(page.posts(), ["/api/fog/arm", "/api/fog/start"]);
  assert.equal(page.toast(), "Fog starting");
});

test("a double tap doesn't start fog, for the program either", async () => {
  const page = await openPage();
  page.el("progRep").value = "5";
  for (const id of ["btnStart", "btnProgStart"]) {
    page.el(id).click();
    await page.wait(150);
    page.el(id).click();
    await page.wait(50);
  }
  assert.deepEqual(page.posts(), []);
  await page.wait(1000);  // still armed: a deliberate tap works
  page.el("btnStart").click();
  await page.wait(10);
  assert.deepEqual(page.posts(), ["/api/fog/arm", "/api/fog/start"]);
});

test("an arm that isn't confirmed runs out", async () => {
  const page = await openPage();
  page.el("btnStart").click();
  assert.equal(page.el("btnStart").textContent, "CONFIRM START");
  await page.wait(4100);
  assert.equal(page.el("btnStart").textContent, "START FOG");
  page.el("btnStart").click();
  await page.wait(10);
  assert.deepEqual(page.posts(), []);
});

for (const [start, stop] of [["btnStart", "btnStop"], ["btnStart", "btnProgStop"],
                             ["btnProgStart", "btnStop"], ["btnProgStart", "btnProgStop"]]) {
  test(`${stop} while ${start} is being sent cancels it`, async () => {
    const page = await openPage();
    page.el("progRep").value = "5";
    let armAnswered;
    page.answer = (path) => path === "/api/fog/arm"
      ? new Promise((resolve) => { armAnswered = () => resolve({ body: { ok: true } }); })
      : { body: { ok: true } };
    await confirmStart(page, start);
    await settle();
    page.el(stop).click();
    await settle();
    armAnswered();
    await page.wait(50);
    assert.equal(page.posts().filter((p) => p.endsWith("/start")).length, 0);
    assert.match(page.toast(), /stopped|Stop sent/i);
  });
}

test("STOP disarms START, and a start answered after STOP isn't announced", async () => {
  const page = await openPage();
  page.el("progRep").value = "5";
  for (const id of ["btnStart", "btnProgStart"]) {
    page.el(id).click();
    await page.wait(1000);
    page.el("btnStop").click();
    await page.wait(10);
    page.el(id).click();
    await page.wait(10);
    assert.deepEqual(page.posts().filter((p) => p !== "/api/fog/stop"), [], id);
  }
  await page.wait(5000);
  let startAnswered;
  page.answer = (path) => path === "/api/fog/start"
    ? new Promise((resolve) => { startAnswered = () => resolve({ body: { ok: true } }); })
    : { body: { ok: true } };
  await confirmStart(page);
  await page.wait(10);
  await page.el("btnStop").click();
  startAnswered();
  await page.wait(10);
  assert.equal(page.toast(), "Stop sent");
});

test("fog started elsewhere drops the arm", async () => {
  const page = await openPage();
  page.status();
  page.el("btnStart").click();
  page.status({ ble: { fogging: true } });
  assert.equal(page.el("btnStart").textContent, "RUNNING");
  page.status();
  page.el("btnStart").click();
  await page.wait(10);
  assert.deepEqual(page.posts(), []);
});

test("neither Enter held down nor an arm slept over confirms a start", async () => {
  const page = await openPage();
  const held = { repeat: true };
  await page.el("btnStart").fire("keydown", held);
  assert.ok(held.prevented);  // the browser then makes no click of it
  const pressed = { repeat: false };
  await page.el("btnStart").fire("keydown", pressed);
  assert.ok(!pressed.prevented);
  page.el("btnStart").click();
  await page.wait(500);
  page.asleep(60000);
  page.el("btnStart").click();
  await page.wait(10);
  assert.deepEqual(page.posts(), []);
});

test("a STOP that has to wait for the machine says so", async () => {
  const page = await openPage();
  page.answer = () => ({ body: { ok: true, queued: true } });
  for (const id of ["btnStop", "btnProgStop"]) {
    await page.el(id).click();
    assert.match(page.toast(), /own button/);
    assert.ok(page.toastIsError());
  }
  page.status({ ble: { connected: false, link: "scanning", valid: false, stop_pending: true } });
  assert.equal(page.el("alertBanner").hidden, false);
  assert.match(page.el("alertText").textContent, /STOP is waiting/);
  page.status();
  assert.equal(page.el("alertBanner").hidden, true);
});

test("a failed STOP points to the machine's button", async () => {
  const page = await openPage();
  page.answer = () => { throw new Error("no route"); };
  await page.el("btnStop").click();
  assert.match(page.toast(), /STOP failed.*own button/);
});

test("a failed STOP stays on screen until fog is off or a STOP gets through", async () => {
  const page = await openPage();
  page.status({ ble: { fogging: true } });
  page.answer = () => refuse("out of memory");
  await page.el("btnStop").click();
  const alert = () => page.el("alertText").textContent;
  page.eval('toast("Fan saved")');
  page.status();  // may be from before a start that was on its way
  assert.match(alert(), /STOP failed.*own button/);
  for (let s = 0; s < 8; ++s) {
    await page.wait(1000);
    page.status({ ble: { fogging: true } });
  }
  assert.match(alert(), /STOP failed/);
  page.status();
  assert.equal(alert(), "");
  await page.el("btnStop").click();
  assert.match(alert(), /STOP failed/);
  page.answer = () => ({ body: { ok: true } });
  await page.el("btnStop").click();
  assert.equal(page.el("alertBanner").hidden, true);
});

// --- live status ---

test("without news the last status is not shown as live", async () => {
  const page = await openPage();
  page.answer = () => { throw new Error("gone"); };
  page.status({ ble: { fogging: true, run_left_s: 125 } });
  assert.equal(page.el("sFog").textContent, "On · 2:05");
  await page.wait(4000);
  assert.equal(page.el("sFog").textContent, "On · 2:05");
  await page.wait(2500);
  assert.equal(page.el("sFog").textContent, "unknown");
  assert.equal(page.el("linkText").textContent, "Controller offline");
  assert.match(page.el("alertText").textContent, /own button/);
});

test("setting the clock back doesn't keep an old status alive", async () => {
  const page = await openPage();
  page.answer = () => { throw new Error("gone"); };
  page.status();
  page.setClock(-3600000);
  await page.wait(6500);
  assert.equal(page.el("sFog").textContent, "unknown");
  for (const id of ["curTarget", "wifiState", "devTime"]) {
    assert.equal(page.el(id).textContent, "unknown");
  }
  await page.wait(10000);
  assert.equal(page.sockets[0].closed, true);
});

test("a page that comes back into view checks and reconnects at once", async () => {
  const page = await openPage();
  page.answer = () => { throw new Error("gone"); };
  page.status();
  for (let i = 0; i < 6; ++i) {  // the back-off grows
    page.sockets.at(-1).onclose();
    await page.wait(40000);
  }
  page.status();
  page.sockets.at(-1).onclose();
  const before = page.sockets.length;
  await page.wait(4000);
  assert.equal(page.sockets.length, before);
  page.asleep(60000);
  assert.equal(page.el("sFog").textContent, "Off");
  page.showAgain();
  assert.equal(page.el("sFog").textContent, "unknown");
  assert.equal(page.sockets.length, before + 1);
  page.showAgain();  // one attempt is enough
  assert.equal(page.sockets.length, before + 1);
});

test("without machine data fog is not shown as off", async () => {
  const page = await openPage();
  page.status({ ble: { valid: false } });
  assert.equal(page.el("sFog").textContent, "…");
});

test("a dead connection is replaced, a quiet one kept for a while", async () => {
  const page = await openPage();
  page.answer = () => { throw new Error("gone"); };
  page.status();
  const socket = page.sockets.at(-1);
  await page.wait(12000);
  assert.equal(socket.closed, false);
  await page.wait(10000);
  assert.equal(socket.closed, true);
  assert.ok(page.sockets.length > 1);
  assert.ok(page.requests.length > 1);  // and it polls meanwhile
  page.status();
  assert.equal(page.el("alertBanner").hidden, true);
  assert.equal(page.el("sFog").textContent, "Off");
});

test("a program that has to stop fog first says so", async () => {
  const page = await openPage();
  const program = { running: true, phase: "off", repeats: 5, phase_remaining_ms: 900 };
  page.status({ program: { ...program, cycle: 0 } });
  assert.equal(page.el("progState").textContent, "stopping fog first · 1s");
  page.status({ program: { ...program, phase: "on", cycle: 1 } });
  assert.equal(page.el("progState").textContent, "on · pulse 1/5 · 1s");
});

test("firmware on trial is announced", async () => {
  const page = await openPage();
  page.status({ fw_confirmed: false });
  assert.match(page.el("fwState").textContent, /keep Wraith powered/);
  page.status();
  assert.equal(page.el("fwState").textContent, "Installed build: 2612010000");
});

// --- requests ---

test("a reply that stalls half-way is given up", async () => {
  const page = await openPage();
  page.answer = () => ({ body: new Promise(() => {}) });
  page.el("btnStop").click();
  await page.wait(10500);
  assert.match(page.toast(), /STOP failed \(network\)/);
});

test("an unreadable reply is a failure", async () => {
  const page = await openPage();
  page.answer = () => ({ text: '{"ok":tr' });
  await page.el("btnStop").click();
  assert.match(page.toast(), /unreadable reply/);
});

test("the slider's last value is the last one sent, one request at a time", async () => {
  const page = await openPage();
  const replies = [];
  page.answer = () => new Promise((resolve) => replies.push(() => resolve({ body: { ok: true } })));
  const fan = page.el("fan");
  const sent = () => page.requests.filter((r) => r.path === "/api/fan").map((r) => r.body.value);
  for (const [type, value] of [["input", 40], ["input", 45], ["change", 45], ["input", 80],
                               ["change", 80]]) {
    fan.value = value;
    fan.fire(type);
    await settle();
  }
  assert.deepEqual(sent(), [40]);
  replies.shift()();
  await page.wait(5);
  assert.deepEqual(sent(), [40, 80]);
  replies.shift()();
  await page.wait(5);
  assert.deepEqual(sent(), [40, 80]);
});

test("a slider being dragged isn't moved by a status", async () => {
  const page = await openPage();
  const fan = page.el("fan");
  fan.fire("pointerdown");
  fan.value = 95;
  page.status({ ble: { fan: 50 } });
  assert.equal(fan.value, 95);
  fan.fire("pointercancel");
  page.status({ ble: { fan: 50 } });
  assert.equal(fan.value, 50);
});

test("a refused slider value is reported and given back", async () => {
  const page = await openPage();
  page.answer = () => refuse("not connected");
  page.el("fan").value = 90;
  await page.el("fan").fire("change");
  await page.wait(5);
  assert.match(page.toast(), /not connected/);
  page.status({ ble: { fan: 50 } });
  assert.equal(page.el("fan").value, 50);
});

// --- settings ---

test("refused maintenance is not reported as done", async () => {
  const page = await openPage();
  page.answer = () => refuse("setup mode");
  for (const id of ["btnReboot", "btnFactory", "btnWifiForget"]) {
    await page.el(id).click();
    assert.match(page.toast(), /setup mode/);
    assert.ok(page.toastIsError());
  }
});

test("when only the answer is lost, the page doesn't claim either way", async () => {
  const page = await openPage();
  for (const answer of [() => { throw new Error("gone"); }, () => ({ text: "" }),
                        () => ({ status: 503, body: { ok: false, error: "out of memory" } })]) {
    page.answer = answer;
    for (const id of ["btnFactory", "btnReboot", "btnMqttSave", "btnHostSave"]) {
      page.el(id).disabled = false;
      await page.el(id).click();
      assert.match(page.toast(), /may have worked or not/);
    }
  }
});

const kSaves = ["btnRunLimitSave", "btnMqttSave", "btnHostSave", "btnTimeSave"];

test("settings can be saved only after all of them have loaded", async () => {
  const page = await openPage();
  assert.ok(kSaves.every((id) => page.el(id).disabled));
  const complete = deviceConfig();
  const partial = [];
  for (const field of Object.keys(complete).filter((f) => f !== "target_mac")) {
    const c = deviceConfig();
    delete c[field];
    partial.push(c);
  }
  for (const field of Object.keys(complete.mqtt)) {
    const c = deviceConfig();
    delete c.mqtt[field];
    partial.push(c);
  }
  for (const c of [...partial, { ok: false, error: "network" }]) {
    page.answer = () => ({ body: c });
    await page.eval("loadConfig()");
    assert.ok(kSaves.every((id) => page.el(id).disabled), JSON.stringify(c));
  }
  page.answer = () => ({ body: complete });
  await page.eval("loadConfig()");
  assert.ok(kSaves.every((id) => !page.el(id).disabled));
  assert.equal(page.el("runLimit").value, 25);
});

test("a late settings reply doesn't replace the form", async () => {
  const page = await openPage();
  const replies = [];
  page.answer = (path) => path === "/api/config"
    ? new Promise((resolve) => replies.push((changes) =>
        resolve({ body: { ...deviceConfig(), ...changes } })))
    : { body: { ok: true } };
  page.eval("loadConfig()");
  page.eval("loadConfig()");
  await settle();
  replies[1]({ hostname: "new" });
  await page.wait(5);
  page.el("hostname").value = "typed";
  replies[0]({ hostname: "old" });
  await page.wait(5);
  assert.equal(page.el("hostname").value, "typed");
  // A time zone set while the settings are on their way is asked for again.
  page.eval("loadConfig()");
  await settle();
  await page.el("btnTzBrowser").click();
  await settle();
  replies[3]({ timezone: "NEW0" });
  await page.wait(5);
  replies[2]({ timezone: "OLD0" });
  await page.wait(5);
  assert.equal(page.el("tz").value, "NEW0");
});

test("the Settings tab loads what the device allows", async () => {
  const page = await openPage();
  const tab = page.find(".tab").find((t) => t.dataset.tab === "settings");
  const asked = () => page.requests.splice(0).map((r) => r.path);
  page.answer = (path) => ({ body: path === "/api/config" ? deviceConfig()
    : path === "/api/machines" ? { machines: [] } : { networks: [] } });
  asked();
  await tab.click();
  await page.wait(10);
  assert.deepEqual(asked(), ["/api/config", "/api/machines", "/api/wifi/scan"]);
  assert.ok(page.el("tab-settings").classList.has("active"));
  assert.ok(!page.el("tab-control").classList.has("active"));

  const setup = await openPage({ hostname: "192.168.4.1" });
  setup.status({ wifi: { ap_ip: "192.168.4.1", portal: true } });
  setup.requests.length = 0;
  setup.answer = () => ({ body: { networks: [] } });
  await setup.find(".tab").find((t) => t.dataset.tab === "settings").click();
  await setup.wait(10);
  assert.deepEqual(setup.requests.map((r) => r.path), ["/api/wifi/scan"]);
});

test("a preset fills in the whole program", async () => {
  const page = await openPage();
  const chip = page.find(".chip")[0];
  await chip.click();
  assert.deepEqual(["progOn", "progOff", "progRep"].map((id) => page.el(id).value),
                   [chip.dataset.on, chip.dataset.off, chip.dataset.rep]);
});

test("lists say when they could not be loaded", async () => {
  const page = await openPage();
  page.answer = () => refuse("setup mode");
  await page.eval("loadMachines()");
  await page.eval("scanWifi()");
  assert.match(page.el("machineList").text(), /setup mode/);
  assert.match(page.el("wifiList").text(), /setup mode/);
});

test("leaving a machine that still needs a STOP asks first", async () => {
  const page = await openPage();
  page.answer = (path, request) => {
    if (path === "/api/machines") return { body: { machines: [{ mac: "BB", name: "B" }] } };
    const forced = path.endsWith("?force=1") || (request.body && request.body.force);
    return forced ? { body: { ok: true } } : refuse("a STOP is pending", { stop_pending: true });
  };
  await page.eval("loadMachines()");
  const machine = page.el("machineList").children[0];
  page.confirmAnswer = false;
  await machine.click();
  assert.match(page.confirms.at(-1), /may still be fogging/);
  assert.ok(!page.requests.some((r) => r.body && r.body.force));
  page.confirmAnswer = true;
  await machine.click();
  assert.equal(page.toast(), "Machine selected");
  await page.el("btnMachineDisconnect").click();
  assert.equal(page.toast(), "Disconnected");
  assert.ok(page.posts().includes("/api/machine/disconnect?force=1"));
});

test("the time zone is set once, only when nobody has chosen one", async () => {
  const page = await openPage();
  const zones = () => page.requests.filter((r) => r.path === "/api/time");
  page.status();
  await page.wait(10);
  assert.equal(zones().length, 0);
  page.status({ time: { tz_chosen: false }, wifi: { portal: true } });
  await page.wait(10);
  assert.equal(zones().length, 0);
  page.el("ntp").value = "typed.example";
  page.status({ time: { tz_chosen: false } });
  page.status({ time: { tz_chosen: false } });
  await page.wait(10);
  assert.equal(zones().length, 1);
  assert.deepEqual(Object.keys(zones()[0].body), ["timezone"]);
  assert.equal(page.el("tz").value, zones()[0].body.timezone);
  assert.equal(page.el("ntp").value, "typed.example");
});

test("the setup notice names this device", async () => {
  const page = await openPage({ hostname: "192.168.4.1" });
  page.status({ wifi: { ap_ip: "192.168.4.1", portal: true } });
  assert.equal(page.el("setupNotice").hidden, false);
  assert.equal(page.el("setupHost").textContent, "http://wraith-123456.local");
});
