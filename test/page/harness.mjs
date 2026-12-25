// harness.mjs: runs the real page scripts (data/*.js) in Node, on a stand-in page
// with the ids of data/index.html, a clock the test moves and a device it plays.
import { readFileSync } from "node:fs";
import vm from "node:vm";

const root = new URL("../../", import.meta.url);
const read = (path) => readFileSync(new URL(path, root), "utf8");
const scripts = read("tools/web_assets.py").match(/^SCRIPTS = \((.*?)\)/m)[1]
  .split(",").map((name) => name.trim().replaceAll('"', ""));
const source = scripts.map((name) => read("data/" + name)).join("\n");
// Every tag of the page: {id, class, hidden, disabled, value, "data-...": ...}.
const tags = [...read("data/index.html").matchAll(/<[a-z][^>]*>/g)].map(([tag]) =>
  Object.fromEntries([...tag.matchAll(/\s([a-z-]+)(?:="([^"]*)")?/g)].map((m) => [m[1], m[2] ?? ""])));
const pageIds = tags.map((t) => t.id).filter(Boolean);

class ClassList extends Set {
  remove(name) { this.delete(name); }
  contains(name) { return this.has(name); }
  toggle(name, on = !this.has(name)) { on ? this.add(name) : this.delete(name); }
}

class Element {
  constructor(tag = {}) {
    const data = Object.entries(tag).filter(([name]) => name.startsWith("data-"));
    Object.assign(this, { id: tag.id ?? "", value: tag.value ?? "", textContent: "", title: "",
                          hidden: "hidden" in tag, disabled: "disabled" in tag, checked: false,
                          className: tag.class ?? "", options: [], files: [], children: [],
                          dataset: Object.fromEntries(data.map(([k, v]) => [k.slice(5), v])),
                          listeners: {} });
    this.classList = new ClassList(this.className.split(" "));
  }
  addEventListener(type, fn) { (this.listeners[type] ||= []).push(fn); }
  fire(type, event = {}) {
    return Promise.all((this.listeners[type] || []).map((fn) =>
      fn({ preventDefault() { event.prevented = true; }, ...event })));
  }
  click() { return this.disabled ? Promise.resolve() : this.fire("click"); }
  setAttribute() {}
  appendChild(child) { this.children.push(child); }
  replaceChildren(...children) { this.children = children; }
  text() { return [this.textContent, ...this.children.map((c) => c.text())].join(" "); }
}

export const settle = () => new Promise((resolve) => setImmediate(resolve));

// A page that has just loaded. `answer(path, options)` plays the device: it returns
// {status, body} (body: an object), a promise of one, or throws for "no answer".
export async function openPage({ hostname = "192.168.1.50" } = {}) {
  let now = 1_700_000_000_000;
  let sinceLoad = 1000;  // performance.now()
  let nextId = 1;
  const timers = new Map();
  const all = tags.map((tag) => new Element(tag));
  const elements = Object.fromEntries(all.filter((e) => e.id).map((e) => [e.id, e]));
  const withClass = (selector) => all.filter((e) => e.classList.has(selector.slice(1)));
  const page = {
    requests: [],
    sockets: [],
    confirms: [],
    confirmAnswer: true,
    answer: () => ({ body: { ok: true } }),
    el: (id) => elements[id],
    toast: () => elements.toast.textContent,
    toastIsError: () => elements.toast.classList.contains("err"),
    find: withClass,
    visible: true,
    setClock: (ms) => { now += ms; },   // someone sets the clock; no time passes
    asleep: (ms) => { now += ms; },     // time passes, but no timer runs
    posts: () => page.requests.filter((r) => r.method === "POST").map((r) => r.path),
  };

  const addTimer = (fn, ms = 0, every = null) => {
    timers.set(nextId, { at: sinceLoad + ms, fn, every });
    return nextId++;
  };
  async function fetchFromDevice(path, options) {
    const request = { path, method: options.method,
                      body: options.body === undefined ? undefined : JSON.parse(options.body) };
    page.requests.push(request);
    const aborted = new Promise((_, reject) =>
      options.signal.addEventListener("abort", () => reject(new Error("aborted"))));
    aborted.catch(() => {});
    const { status = 200, body, text } = await Promise.race([page.answer(path, request), aborted]);
    return {
      ok: status === 200,
      status,
      json: () => Promise.race([aborted, text === undefined ? body : JSON.parse(text)]),
    };
  }

  const sandbox = {
    document: {
      getElementById: (id) => elements[id] ?? null,
      querySelectorAll: withClass,
      addEventListener: (_type, fn) => { page.showAgain = fn; },
      get hidden() { return !page.visible; },
      createElement: () => new Element(),
    },
    location: { host: hostname, hostname },
    localStorage: { getItem: () => null, setItem() {}, removeItem() {} },
    confirm: (text) => { page.confirms.push(text); return page.confirmAnswer; },
    fetch: fetchFromDevice,
    WebSocket: class {
      constructor() { page.sockets.push(this); this.closed = false; }
      close() { this.closed = true; }
    },
    setTimeout: (fn, ms) => addTimer(fn, ms),
    setInterval: (fn, ms) => addTimer(fn, ms, ms),
    clearTimeout: (id) => timers.delete(id),
    AbortController, console, Intl,
    performance: { now: () => sinceLoad },
    Date: class extends Date {
      constructor(...args) { args.length ? super(...args) : super(now); }
      static now() { return now; }
    },
  };
  vm.createContext(sandbox);
  vm.runInContext(source, sandbox);
  page.eval = (code) => vm.runInContext(code, sandbox);

  // Move the clock, letting replies and timers happen in order.
  page.wait = async (ms) => {
    const end = sinceLoad + ms;
    const moveTo = (at) => { now += at - sinceLoad; sinceLoad = at; };
    for (;;) {
      await settle();
      const due = [...timers].filter(([, t]) => t.at <= end).sort((a, b) => a[1].at - b[1].at)[0];
      if (!due) break;
      const [id, timer] = due;
      moveTo(Math.max(sinceLoad, timer.at));
      if (timer.every === null) timers.delete(id);
      else timer.at = sinceLoad + timer.every;
      timer.fn();
    }
    moveTo(end);
    await settle();
  };
  // The live connection delivers a status; `ble` etc. are merged into a normal one.
  page.status = (changes = {}) => {
    const socket = page.sockets.at(-1);
    if (!socket.isOpen) { socket.isOpen = true; socket.onopen(); }
    socket.onmessage({ data: JSON.stringify(deviceStatus(changes)) });
  };
  await page.wait(10);
  return page;
}

export function deviceStatus({ ble, wifi, time, program, ...rest } = {}) {
  return {
    ble: { link: "connected", connected: true, rssi: -60, valid: true, fogging: false, run_left_s: 0,
           stop_pending: false, density: 24000, fan: 70, batt_a: 80, batt_b: 82, batt_min: 80,
           charger: false, fault: "0x0000", target: "AA", ...ble },
    wifi: { mode: "connected", ip: "192.168.1.50", rssi: -55, bssid: "x", channel: 6,
            portal: false, host: "wraith-123456", ...wifi },
    time: { synced: true, local: "2026-12-25 12:00:00", tz: "GMT0", tz_chosen: true, ...time },
    program: { running: false, phase: "idle", cycle: 0, repeats: 0, phase_remaining_ms: 0,
               last_stop: "", ...program },
    fw_build: 2612010000,
    fw_confirmed: true,
    ...rest,
  };
}

export function deviceConfig() {
  return {
    target_mac: "AA", run_limit_min: 25, timezone: "GMT0", ntp_server: "ntp.lan", hostname: "",
    device_password_set: false,
    mqtt: { enabled: true, host: "broker.lan", port: 1883, transport: "mqtt", path: "/mqtt",
            user: "u", base_topic: "wraith", allow_remote_ignition: false, has_password: true,
            has_ca: false, skip_hostname_check: false, tls_supported: false },
  };
}

// The ids the scripts ask for that the page doesn't have.
export function missingIds() {
  const used = [...source.matchAll(/\$\("([^"]+)"\)/g)].map((m) => m[1]);
  return used.filter((id) => !pageIds.includes(id));
}
