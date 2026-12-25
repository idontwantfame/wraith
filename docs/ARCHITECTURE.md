# Architecture, safety and interfaces

Wraith runs on an ESP32-C3. It holds a BLE link to the fog machine (see
[PROTOCOL.md](PROTOCOL.md)) and serves a web UI, a REST / WebSocket API and an
optional MQTT / Home Assistant integration over Wi-Fi.

```
            +--------------------- ESP32-C3 ---------------------+
  BLE  <----| fogger_ble <-> sequencer / app state <-> web_server |----> browser
 (machine)  |      ^                    |                ^         |     (Wi-Fi)
            | fogger_protocol        mqtt_ha ------------+-------> MQTT broker
            |                 config (NVS)   wifi_mgr   ota       |
            +----------------------------------------------------+
```

## Modules (`src/`, `include/`)

| Module | Role |
|---|---|
| `fogger_protocol.h` | Wire protocol: command builders, status parser, stream reassembler. No Arduino dependencies, so it is host-tested. |
| `fogger_ble`, `fogger_commands.cpp` | NimBLE central: scan, connect / reconnect; commands queued and written from `loop()`, a latched STOP. Reads the live link's signal every 2 s. |
| `sequencer`, `program_watch.h` | Timed programs (on / off / repeat) with safety caps; notices when the machine's output disagrees with the program. |
| `run_limit.h`, `stop_confirm.h` | The time limit for a fog run; whether a delivered STOP really ended the fog. |
| `setup_access.h` | What the open setup network may do. |
| `web_server`, `web_routes_*.cpp` | ESPAsyncWebServer: the UI (compiled into the firmware from `data/` by `tools/web_assets.py`, served gzipped), `/api/*` (fog, settings, OTA), the `/ws` status push, the captive portal. |
| `web_http`, `json_fields.h`, `json_out.h` | How requests are read (complete bodies, typed fields) and answers written, also when memory is short. |
| `mqtt_ha`, `mqtt_settings.h`, `mqtt_state.h` | ESP-IDF esp-mqtt client on its own task, Home Assistant discovery, settings validation, the published state. |
| `wifi_mgr` | Station mode with an open, setup-only access point as fallback, captive portal, mDNS. Joins the strongest access point of the network (full scan, sorted by signal); no roaming afterwards. |
| `ota`, `ota_signing.h`, `fw_marker.h`, `fw_version`, `boot_trial.h` | Signature-checked OTA, the embedded build number, the downgrade floor, the trial of new firmware. |
| `config` | Settings in NVS behind one writer lock. |
| `timekeeper` | SNTP, POSIX time zone. The page works the zone out from the browser (`data/timezone.js`). |
| `main.cpp` | Wiring, the boot sequence, the watchdog, the serial console (`stop`, `x`, `status`, `poweroff`). |

All of it is tested on a computer: the real sources run against stand-ins for the
Arduino core, NimBLE, the web server, NVS and MQTT, with a model fog machine
(`test/support/`).

Hardware-facing work (BLE writes, Wi-Fi changes) happens only on the `loop()`
task; other tasks hand requests over through mutex-guarded or atomic state.

## Safety rules (don't regress)

- Fog never starts by itself: not on boot, not on reconnect, not from a
  retained MQTT message.
- **Stop always works**, from every interface, and is latched: it is retried
  until the machine has acknowledged it, and repeated if the machine's own report
  still shows fog 2 s later. Without a link it waits, the answer says so
  (`queued`), and the page points to the machine's own button.
- **Every connect starts with a stop.** Whatever the machine was doing before
  (a dropped link, a restarted controller), it is told to stop first. That
  includes fog started with the original remote or the machine's own button.
- A stop also goes out before every reboot, OTA and factory reset, and to the old
  machine before switching to another. If that machine can't be reached, the
  switch is refused until someone confirms it (`force`): a stop is only ever sent
  to the machine it was meant for.
- A stop overrides every start: it takes back the arm step, ends any program, and
  the page doesn't send a start that was still on its way.
- Starting is two-step on the server: `POST /api/fog/arm`, then
  `POST /api/fog/start` within 8 s. The UI asks for a second tap, and ignores one
  that comes within 0.4 s (a double tap). No fog starts during an update.
- **Fog started from Wraith ends by itself.** Fog started by hand or over MQTT is
  stopped after the limit in Settings (`run_limit.h`): 10 minutes by default,
  1 to 120, never unlimited. Starting again meanwhile doesn't extend the run, and
  the clock runs on without telemetry or a link. Once the limit is reached, the
  stop is repeated until it is delivered. If the machine ends or refuses a run
  itself, a stop is sent too, so it can't come back on untimed. Fog started with
  the machine's own button isn't timed, and a controller restart loses the clock.
- Programs: at most 60 s per pulse and a 2-hour total runtime; a manual or MQTT
  command cancels a running program. The serial `stop` cancels programs too.
- **A program never restarts fog the machine stopped.** During each pulse it
  watches the machine's output byte (`program_watch.h`): if output stops early
  (the machine's button, its protection) or never starts, the program ends with
  a stop, and `/api/status` says why (`program.last_stop`). Pulses too short to
  judge one by one end the program after two in a row without any output. If fog
  already runs when a program starts, it is stopped first, so that the program
  begins with its own pulse. Limit: the machine
  needs up to ~0.65 s to switch, so a stop in roughly the first second of a
  pulse, or just before its scheduled end, looks like the program's own; then
  the next pulse still starts. Short-pulse programs (e.g. 1 s strobe) should be
  stopped from Wraith.
- Remote control over MQTT (start, density, fan) is off by default. Turning it
  on needs the device password. Stop is always accepted.
- OTA is refused while fog runs or a stop is still pending, and again just before
  the new image is made bootable.
- **Low memory must not reboot the controller.** The firmware is built with C++
  exceptions, so an uncaught `std::bad_alloc` on any task aborts the chip. On
  2026-10-22 one did: the web status push, then sent on every BLE frame, ran
  the heap out while a browser loaded the UI. So every step of `loop()`, every web
  handler and every callback on another task catches it, skips its work and is
  tried again; a web request gets 503, or a closed connection when there isn't
  room even for that. The web libraries don't catch it, so the build changes the
  downloaded AsyncTCP (`tools/library_fixes.py`): running out inside them costs that
  connection only. 1 KB is set aside for throwing the exception itself
  (`wraithExceptionReserve()`; the SDK's default is none, which aborts). Lists
  that others can fill (nearby machines and networks) are limited. Status pushes
  (WebSocket and MQTT) go out at most once a second. A WebSocket client may queue
  at most 4 messages and is dropped when it stops reading (a dead page used to
  hold ~38 KB); pushes go to each client by its id, because the library's
  `textAll()` reads freed memory when it drops one. `/api/status` reports `heap`, `ws_clients` and `boot`
  (reset reason, uptime).
- **`loop()` must keep running**: it is what sends a stop. A Bluetooth operation
  the machine doesn't answer is cut off by dropping the link (after 2 s for a
  write, 10 s while connecting), and if `loop()` makes no pass for 45 s, a timer
  restarts the controller, which then connects and sends a stop.
- Power-off (web, API, serial, MQTT) is sent only while connected, never after
  a reconnect, so a machine someone just switched on is never switched straight
  back off. It ends any program first. Until the link drops (at most 15 s), fog
  start, density and fan are refused, and a program started meanwhile never
  fogs (it ends as "machine did not start"). Wraith never sends `03 00`, which
  the remote uses after the machine's own power control, so that control keeps
  working (verified 2026-10-22).
- **If the controller dies, the machine keeps fogging for about a minute.** In
  attended tests (2026-10-21), pulling the ESP32's power mid-fog left the
  machine spraying for roughly 60 s before it stopped by itself. Nothing on the
  controller can send a stop then, so avoid anything that resets it while fog
  runs. Opening the USB console with DTR / RTS turned off resets the C3
  (tested 2026-10-22), so `pio device monitor` keeps both on, and other
  terminals must too. A normal disconnect is different: it sends a stop first.

## Security model

- The web UI and API have no login: they are meant for a trusted LAN. Every
  `/api` request, reads included, needs an `X-Requested-With` header, a `Host` of
  the device IP or `<hostname>.local`, and no foreign `Origin` (CSRF /
  DNS-rebinding protection); `/ws` needs the last two, as browsers can't add a
  header there. JSON routes are POST-only and refuse chunked bodies (the web
  library writes past its buffer on them), and a strict Content-Security-Policy
  keeps radio-supplied names (BLE, SSIDs) from running as code.
- The setup access point is **open**, so onboarding needs only a phone. It is
  up only while Wraith has no working Wi-Fi: first boot or after Forget Wi-Fi
  (until set up), or, with a network saved, when it fails three times **within
  the first 10 minutes after power-on** (it closes again after that once nobody
  is on it; later failures are just retried, so power-cycle Wraith to
  reconfigure; a restart of any other kind doesn't open it). While it is up, the server allows only `GET /api/status`,
  `GET /api/wifi/scan`, `POST /api/wifi/connect`, the two stop routes
  (`/api/fog/stop`, `/api/program/stop`) and the status push (`/ws`), for every
  client (`setup_access.h`);
  everything else (starting fog, power-off, MQTT, OTA, settings) is refused.
  STOP is allowed because this network can appear while fog runs. Residual
  risks: the home Wi-Fi password typed during setup crosses the open network
  unencrypted, and someone nearby while it is up can stop fog, or point Wraith
  at their own network and then use it there. WPA3 "Enhanced Open" (encrypted,
  no password) would close the first; ESP-IDF supports it on a C3 access point
  only from 6.1 (Arduino 4.0), so revisit once that is stable.
- The **device password** authorises remote fog START over MQTT. The user
  chooses it the first time they allow remote START; it is needed again to
  change the broker / topic / TLS trust while remote START is on. A factory
  reset clears it, which is also how a forgotten one is recovered. Anyone on
  the LAN can still use the web UI (no login), so it guards the broker-wide
  remote-START channel, not the LAN.
- OTA images must be signed (RSA-2048 / SHA-256); the signature is checked
  before the new image is made bootable. Each image carries a build number and
  the device refuses anything older than the newest build that has worked on it.
- **New firmware is on trial** until `loop()` has run for a minute with a network
  up, or until someone restarts it from the page (`boot_trial.h`). If it restarts
  before that, the bootloader goes back to the previous firmware, and only a
  confirmed build raises the downgrade floor. No other update is accepted
  meanwhile. Losing power in that minute also brings the previous firmware back,
  and so does a restart while the saved network is out of reach.
- Settings that belong together are written so that a power cut can't leave
  remote START allowed for a broker it wasn't allowed for, or send an old
  password to a new account.
- MQTT: retained commands are ignored, and a retained `fog/set` is cleared on
  connect. TLS (`mqtts`, `wss`) is compiled out on the ESP32-C3 for lack of RAM
  (`WRAITH_MQTT_TLS=0`).
- Not done: flash encryption and secure boot. Both need eFuse provisioning.

## HTTP API

Every request needs an `X-Requested-With` header (any value). POST bodies are JSON
with a `Content-Length`; a missing field or one of the wrong type is refused
(400), not replaced by a default. Answers are `{"ok": true}` or
`{"ok": false, "error": "..."}`. `/ws` pushes the same JSON as `/api/status` about
once a second. It takes nothing: a client that sends anything, a ping included, is
disconnected, because the library's parser isn't safe with input from the network.

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/status` | Machine link, fog state (incl. `run_left_s` until the time limit, `stop_pending`), batteries, machine report, program (incl. `last_stop`; `cycle` 0 while it stops earlier fog), Wi-Fi (incl. access point `bssid` / `channel`), MQTT, time (incl. `tz_chosen`), `fw_build`, `fw_confirmed` (false during the trial after an update), `heap` (`free`, `min_free` since boot, `max_block`), `boot` (`reason`, `reason_code`, `uptime_s`), `ws_clients` |
| GET | `/api/config` | Saved settings (never returns passwords) |
| POST | `/api/fog/arm`, `/api/fog/start` | Two-step fog start |
| POST | `/api/fog/stop` | Stop fog and any program. `"queued": true` means there is no link and the stop is sent on the next connect |
| POST | `/api/fog/limit` | `{"minutes": 1..120}`: longest fog run; applies at once |
| POST | `/api/density` | `{"value": 8000..40000}` |
| POST | `/api/fan` | `{"value": 35..100}` |
| POST | `/api/program/start` | `{"on_sec", "off_sec", "repeats"}`; needs the arm step like a start |
| POST | `/api/program/stop` | The same |
| GET | `/api/machines` | Discovered machines and the saved target |
| POST | `/api/machine/select`, `/api/machine/disconnect` | `{"mac"}` / clear the target. While a stop for the current machine can't be delivered: refused with `"stop_pending": true`, unless forced (`"force": true` in the body / `?force=1`) |
| POST | `/api/machine/power_off` | Stop any program and switch the machine off (one-way: its own button switches it on) |
| GET | `/api/wifi/scan` | Cached networks (`?force=1` rescans) |
| POST | `/api/wifi/connect` | `{"ssid", "pass"}` |
| POST | `/api/wifi/forget` | Forget the saved network and restart into the setup access point; refused while fog runs |
| POST | `/api/mqtt` | Broker settings; reboots. `device_password` is needed to allow remote control (the first time, it sets it; 8+ characters). |
| POST | `/api/hostname`, `/api/time` | mDNS name; time zone (POSIX) and NTP server (kept if left out) |
| POST | `/api/ota?sig=<url-encoded base64>` | Multipart upload of `firmware.bin` |
| POST | `/api/reboot`, `/api/factory_reset` | Reboot; erase settings, device password included (keeps the OTA floor) |

Example, stop from a script:
`curl -X POST -H 'X-Requested-With: fogger' http://wraith-xxxxxx.local/api/fog/stop`

## MQTT / Home Assistant

Topics are `<base>/<device id>/...`, where `<base>` defaults to `wraith` and the
device id is `wraith-xxxxxx` (from the chip's MAC).

| Topic | Direction | Payload |
|---|---|---|
| `.../state` | device → broker, retained | JSON: `fog`, `density`, `fan`, `batt_a`, `batt_b`, `batt_min`, `charger`, `charge_done`, `fault`, `link`, `rssi`, `connected`, `time`. The machine's values are `null` while there is no link to it. Sent at most once a second when something changes, and every 5 s regardless. |
| `.../status` | device → broker, retained | Availability: `online` once the command topics are subscribed (asked again every 5 s until they are) / `offline` |
| `.../fog/set` | broker → device | `ON` / `OFF` (`ON` only when remote control is allowed) |
| `.../density/set`, `.../fan/set` | broker → device | Raw values as above (only when remote control is allowed) |
| `.../power/set` | broker → device | `OFF` switches the machine off (always accepted, like stop) |

Home Assistant discovery (`homeassistant/...`) follows the remote-control
setting: when it is off, HA shows Stop and Power off buttons and read-only
sensors; when it is on, a fog switch and density / fan sliders appear as well.

## Storage and flash layout (don't change)

- NVS namespace `ulface`: the project's original name. Renaming it would orphan
  every saved setting on existing devices.
- `partitions_ota.csv` (4 MB): NVS, OTA data, two 1.8 MB app slots, a
  file-system partition (`spiffs`, at `0x390000`), core dump. OTA can't change
  the partition table on devices in the field, so keep it as it is.
- The web UI is part of the firmware image, so it is signed with it and
  updated with it. The file-system partition is unused (older builds served
  the UI from it).

## Hardware checks

Passed in attended tests (2026-10-20/21, build 2610151253; evidence in the
ULFACE repo, `docs/HANDOFF_2026-10-21.md`): 30 s and 90 s fog runs; normal
Disconnect while fogging (stop sent first); web / API stop during a program
(later pulses cancelled); removing the machine's batteries mid-program (program
aborted, stop on reconnect, no restart).

Passed in attended tests on 2026-10-22 (builds 2610212053 to 2610221112):

- The machine's own button during a program ends it ("machine stopped", no
  next pulse): the 2026-10-21 bug is fixed.
- Power off from the web UI, the serial console and Home Assistant, idle and
  mid-program (fog stops at once, program ends "powered off", the machine is
  dark and the link down 9-11 s later, no reconnect). After a power-on with
  its own button, Wraith reconnects within seconds and fogs normally.
- The machine's own power control with Wraith connected switches it off.
- Serial `status` and `stop` over USB, also mid-program, with no board reset
  (DTR / RTS on; with them off every open reset the board).
- Machine reports: re-seating the tank gives `0x0200` (amber banner); with the
  tank out a start is refused with `0x0008` (red banner, no fog); a flat pack
  gave `0x0001`, then the machine switched itself off.
- A continuous run of 3 min 41 s, steady, stopped promptly. The pack reading
  34% at the start was then flat.
- Fog while the charger is connected (19 s, output flag correct), and at the
  density / fan extremes (8000 / 35 and 40000 / 100).
- MQTT over WebSocket against a real broker listener (state, HA buttons).
- Phone onboarding through the open setup network: the sign-in page opened by
  itself (one phone). Repeated on build 2610221112: about 52 KB free in setup
  mode (MQTT paused), and no restart after joining.
- Memory: two browsers force-reloading at once (lowest 280 bytes, no restart);
  a reboot with a page open (no retry storm); heap flat over 5-minute phases
  with nothing connected, polled once a second, and one page open.

Still to verify:

- Everything changed after build 2610221112, which so far has run only in the tests
  on a computer. With someone at the machine:
  - the time limit (set 1 minute), and STOP from the setup network;
  - STOP on connect: start fog with the machine's button while Wraith is off, then
    power Wraith; restart Wraith and drop the link during fog;
  - Disconnect and switching machines during fog, with the machine in and out of
    range;
  - a short-pulse program with the tank out ends after two pulses; a program
    started during fog stops it first;
  - an update on a spare device: confirmed after a minute (`fw_confirmed`), and
    back to the previous firmware when power is cut before that;
  - several browsers reloading at once, and a request with a thousand parameters
    (`/?a&a&a...`): `boot.uptime_s` keeps rising;
  - Home Assistant shows "unknown" values after the machine is switched off.
- The 10-minute fallback window (needs the router unreachable), and that a restart
  from the page doesn't open it.
- How visibly the output differs across density / fan levels; how long a full
  charge lasts.
- Onboarding on both iOS and Android.

Known limits: a page load costs 10-15 KB of heap for a moment, so several
devices loading at once can push the free heap down to a few hundred bytes
(guarded, no crash). Cheaper reloads (ETag) and a single-file UI would reduce
it.
