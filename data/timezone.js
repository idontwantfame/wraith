"use strict";

// timezone.js: this browser's time zone as a POSIX TZ string, which is what the
// controller's clock understands (e.g. "CET-1CEST,M3.5.0,M10.5.0/3").
//
// A browser only knows the zone's name and its offset at a given moment, so the
// rule is worked out from the clock changes of the coming years: each is described
// as "the n-th (or last) weekday of a month at a time", and only a description that
// fits every one of those years is used. Tested in test/page/timezone.test.mjs.

const kTzYears = 10;  // enough to tell "4th Sunday" from "last Sunday"
const kDayMs = 86400000;
const kMinuteMs = 60000;

// Minutes east of UTC at time `ms`.
const offsetAt = (ms) => -new Date(ms).getTimezoneOffset();

// The clock changes of a year: [{at, before, after}], `at` to the minute.
function clockChanges(year) {
  const changes = [];
  const end = Date.UTC(year + 1, 0, 1);
  for (let day = Date.UTC(year, 0, 1); day < end; day += kDayMs) {
    const before = offsetAt(day);
    const after = offsetAt(day + kDayMs);
    if (before === after) continue;
    let low = day;
    let high = day + kDayMs;
    while (high - low > kMinuteMs) {
      const mid = low + Math.floor((high - low) / 2 / kMinuteMs) * kMinuteMs;
      if (offsetAt(mid) === before) low = mid;
      else high = mid;
    }
    changes.push({ at: high, before, after });
  }
  return changes;
}

// The ways to write one change as [month, week, weekday, minutes], week 5 = last.
// The time is the clock's before the change; 00:00 is also 24:00 the day before.
function changeRules(change) {
  const wall = change.at + change.before * kMinuteMs;
  const rules = [];
  for (const earlier of [0, 1]) {
    const d = new Date(wall - earlier * kDayMs);
    const minutes = d.getUTCHours() * 60 + d.getUTCMinutes() + earlier * 1440;
    const month = d.getUTCMonth() + 1;
    const day = d.getUTCDate();
    const daysInMonth = new Date(Date.UTC(d.getUTCFullYear(), month, 0)).getUTCDate();
    const weeks = [Math.ceil(day / 7)];
    if (day + 7 > daysInMonth) weeks.unshift(5);
    for (const week of weeks) {
      if (week === 5 && day + 7 <= daysInMonth) continue;
      rules.push([month, week, d.getUTCDay(), minutes].join());
    }
  }
  return rules;
}

function commonRule(changes) {
  const [first, ...rest] = changes.map(changeRules);
  return first.find((rule) => rest.every((rules) => rules.includes(rule)));
}

function hoursText(minutes) {
  const abs = Math.abs(minutes);
  const rest = abs % 60;
  return (minutes < 0 ? "-" : "") + Math.floor(abs / 60) +
         (rest ? ":" + String(rest).padStart(2, "0") : "");
}

function ruleText(rule) {
  const [month, week, weekday, minutes] = rule.split(",").map(Number);
  return `M${month}.${week}.${weekday}` + (minutes === 120 ? "" : "/" + hoursText(minutes));
}

// The zone's own abbreviation when it has a plain one ("CET"), else `fallback`.
function zoneName(ms, fallback) {
  try {
    const parts = new Intl.DateTimeFormat("en-GB", { timeZoneName: "short" }).formatToParts(ms);
    const name = (parts.find((p) => p.type === "timeZoneName") || {}).value || "";
    return /^[A-Z]{3,5}$/.test(name) ? name : fallback;
  } catch (_) {
    return fallback;
  }
}

// {tz, exact}. `exact` is false when the zone changes its clocks in a way POSIX can't
// describe; `tz` is then the offset that applies now.
function browserTimezone(now = Date.now()) {
  const year = new Date(now).getUTCFullYear();
  const years = Array.from({ length: kTzYears }, (_, i) => clockChanges(year + i));
  // POSIX counts offsets westwards: UTC+1 is written "-1".
  const fixed = () => zoneName(now, "STD") + hoursText(-offsetAt(now));
  if (years.every((changes) => changes.length === 0)) return { tz: fixed(), exact: true };
  if (!years.every((changes) => changes.length === 2)) return { tz: fixed(), exact: false };
  const all = years.flat();
  const forward = all.filter((c) => c.after > c.before);
  const back = all.filter((c) => c.after < c.before);
  const std = back[0] ? back[0].after : 0;
  const dst = back[0] ? back[0].before : 0;
  const start = forward.length === kTzYears && commonRule(forward);
  const end = back.length === kTzYears && commonRule(back);
  const sameOffsets = forward.every((c) => c.before === std && c.after === dst) &&
                      back.every((c) => c.before === dst && c.after === std);
  if (!start || !end || !sameOffsets) return { tz: fixed(), exact: false };
  const dstOffset = dst - std === 60 ? "" : hoursText(-dst);
  return {
    tz: zoneName(back[0].at, "STD") + hoursText(-std) +
        zoneName(forward[0].at, "DST") + dstOffset + "," + ruleText(start) + "," + ruleText(end),
    exact: true,
  };
}
