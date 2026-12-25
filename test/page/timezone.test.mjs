// timezone.test.mjs: data/timezone.js. For each zone, the C library must read the
// rule it writes as the offsets that JavaScript gives for the zone itself, for years
// to come (its own, as the system's time zone data can be of another date). Needs
// python3.
// Run: node --test test/page/*.test.mjs
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import vm from "node:vm";

const source = readFileSync(new URL("../../data/timezone.js", import.meta.url), "utf8");
const kNow = Date.UTC(2026, 11, 25);
const kEveryHours = 5;  // samples; not a divisor of a day, so all hours are hit

function posixFor(zone) {
  process.env.TZ = zone;
  const context = vm.createContext({ Date, Intl });
  vm.runInContext(source, context);
  return vm.runInContext(`browserTimezone(${kNow})`, context);
}

const kSamples = Math.floor((3 * 365 * 24) / kEveryHours);

// Offsets (minutes east) of a zone over three years, from JavaScript.
function zoneOffsets(zone) {
  process.env.TZ = zone;
  return Array.from({ length: kSamples }, (_, i) =>
    0 - new Date(kNow + i * kEveryHours * 3600000).getTimezoneOffset());
}

// The same for POSIX strings, from the C library.
function libraryOffsets(zones) {
  const code = `
import json, os, sys, time
out = []
for zone in json.load(sys.stdin):
    os.environ["TZ"] = zone
    time.tzset()
    out.append([time.localtime(${kNow / 1000} + i * 3600 * ${kEveryHours}).tm_gmtoff / 60
                for i in range(${kSamples})])
json.dump(out, sys.stdout)`;
  const run = spawnSync("python3", ["-I", "-c", code],
                        { input: JSON.stringify(zones), encoding: "utf8", maxBuffer: 1 << 28 });
  assert.equal(run.status, 0, run.stderr);
  return JSON.parse(run.stdout);
}

test("zones with a rule get exactly their own offsets", () => {
  const zones = ["Europe/Warsaw", "Europe/London", "Europe/Dublin", "Europe/Helsinki", "UTC",
                 "America/New_York", "America/Los_Angeles", "America/St_Johns", "America/Phoenix",
                 "America/Santiago", "Asia/Tokyo", "Asia/Kolkata",
                 "Asia/Kathmandu", "Asia/Beirut", "Australia/Sydney", "Australia/Lord_Howe",
                 "Australia/Adelaide", "Pacific/Auckland", "Pacific/Chatham", "Pacific/Marquesas"];
  const written = zones.map(posixFor);
  written.forEach((w, i) => assert.ok(w.exact, zones[i]));
  const offsets = libraryOffsets(written.map((w) => w.tz));
  zones.forEach((zone, i) => {
    const wrong = zoneOffsets(zone).findIndex((offset, k) => offset !== offsets[i][k]);
    assert.equal(wrong, -1, `${zone}: ${written[i].tz} is wrong at sample ${wrong}`);
  });
});

test("the usual zones read as people know them", () => {
  assert.equal(posixFor("Europe/Warsaw").tz, "CET-1CEST,M3.5.0,M10.5.0/3");
  assert.equal(posixFor("Europe/London").tz, "GMT0BST,M3.5.0/1,M10.5.0");
  assert.match(posixFor("America/New_York").tz, /^[A-Z]+5[A-Z]+,M3\.2\.0,M11\.1\.0$/);
});

test("a zone without a POSIX rule gets today's offset and says so", () => {
  const morocco = posixFor("Africa/Casablanca");  // follows Ramadan
  assert.equal(morocco.exact, false);
  assert.equal(libraryOffsets([morocco.tz])[0][0], zoneOffsets("Africa/Casablanca")[0]);
});

test("every zone gives something the device accepts", () => {
  for (const zone of Intl.supportedValuesOf("timeZone")) {
    const { tz } = posixFor(zone);
    assert.match(tz, /^[A-Z]{3,5}-?\d{1,2}(:\d\d)?([A-Z]{3,5}(-?\d{1,2}(:\d\d)?)?,M[^,]+,M[^,]+)?$/);
    assert.ok(tz.length <= 63);
  }
});
