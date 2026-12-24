# Fuel cost splitter – decisions (updated 2026-12-20)

Car: BMW E87 116i, 2006 (pre-03/2007 → K-line on OBD, no CAN on OBD port).

| # | Topic | Decision |
|---|-------|----------|
| 1 | Who's in the car | Phone detection over BLE using each phone's IRK (one-time pairing with ESP32), Android + iOS; fully passive afterwards |
| 2 | UI / data | Data offline on ESP32; plain web page served by ESP32 over its own Wi-Fi hotspot (no native app, no Web Bluetooth) |
| 3 | Fuel per trip | DME fuel-consumption counter from K-CAN: **0x1D0 bytes 4–5** (found 2026-12-20, see below) |
| 4 | Power | **Ignition (KL15) fuse tap** (2026-12-20). Earlier plan: constant 12 V + deep sleep with wake on CAN – dropped, see "Power supply" |
| 5 | Several phones present | Travelling together → cost split equally among all detected phones |
| 6 | Fuel price | Device detects refuel (tank level jump); refueler enters amount paid on web page |
| 7 | Settlement | Device only displays balances; settling done externally in Tricount. **Each refuel payment is split among people in proportion to the fuel burnt since the previous refuel** (2026-12-20) – no litre calibration or price per litre needed |
| 8 | Mounting | Hidden behind glovebox, near junction box (K-CAN, PT-CAN, fuse taps) |
| 9 | No phone detected | Segment assigned to "Unknown"; can be reassigned later on the web page |
| 10 | People change mid-trip | Trip split into segments; new segment whenever the set of detected phones changes (with debounce) |
| 11 | Seamlessness | One-time setup per person; recognition needs no Wi-Fi connection; Wi-Fi only joined on demand |
| 12 | CAN transceiver | Plain TJA1055T (SO-14; /3 not available locally) + level-shifter module (5 ch: RXD, TXD, EN, STB, ERR; Kamami KAmodTXS0108 = TI TXS0108E, identified from photos 2026-12-20 – earlier notes said BSS138) between 5 V transceiver and 3.3 V ESP32; K-CAN only. **Transceiver in normal mode (STB=H, EN=H), TWAI controller in listen-only** – transceiver listen-only mode (EN=L) never received in the car |
| 13 | Development without the car | Firmware core (`carcore.h`) is Arduino-free; PlatformIO env `replay` reads candump lines over USB from `tools/replay.py`; `tools/host_test.cpp` runs the same decoder on a log on the PC |

OBD port: debugging only, not for the final install.

## Decoded K-CAN IDs (E87, from car logs 2026-12-20)
Dashboard at the time of the log: odometer 238 109 km, range 591 km, fuel gauge ≈ 7/8.

| ID | Rate | Bytes | Meaning | Status |
|----|------|-------|---------|--------|
| 0x0AA | 10 Hz | 4–5 LE / 4 | Engine RPM (0xFFFF = invalid, ignition off) | confirmed (idle ~1090 cold → ~800 warm, holds 1500/2500/3400) |
| 0x130 | ~10 Hz | 0 | Terminal status: 0x00 off/key out, 0x40 key in, 0x41 KL R, 0x45 KL15 (ignition), 0x55 cranking | confirmed |
| 0x1D0 | 10 Hz | 0 | Coolant temp, value − 48 °C (6 °C cold start → 54 °C) | likely |
| 0x1D0 | 10 Hz | 1 | Oil temp?, value − 48 °C (9 → 34 °C) | likely |
| 0x1D0 | 10 Hz | **4–5 LE** | **Fuel consumption counter**, wraps at 65536. 0 before start, counts while engine runs, freezes at engine off, **resets to 0 ~6 s after engine off** | confirmed counter; units probably µl (warm idle ≈ 230/s ≈ 0.83 L/h, 3400 rpm ≈ 1100/s ≈ 4 L/h) – calibrate refuel-to-refuel |
| 0x330 | 0.1 Hz | 0–2 LE | Odometer in km (0x03A21D = 238 109) | confirmed (matches dashboard) |
| 0x330 | 0.1 Hz | 3 | Fuel in tank, litres (0x30/0x31 = 48/49 L; gauge ≈ 7/8) | likely |
| 0x330 | 0.1 Hz | 6–7 LE >> 4 | Range in km (0x24FC >> 4 = 591 km) | confirmed (matches dashboard) |
| 0x349 | ~5 Hz | 0–1, 2–3 LE | Two fuel-level sender values (noisy, sloshing) | likely |
| 0x380 | rare | 0–6 | VIN last 7 chars, ASCII | confirmed |

Firmware implications:
- Accumulate 0x1D0 counter deltas (modulo 65536) only while engine runs; treat a drop to 0 after engine off as a reset, not a wrap.
- One engine run of ~7.3 min (cold, mostly idle + revs) = 217 747 counts (≈ 0.22 L if µl). Host test reproduces this (0.2167 L for the run).
- Refuel detection (decision #6): 0x330 byte 3 (litres) is a clean candidate – jump of several litres while parked.
- 0x330 comes only every ~10 s → odometer resolution 1 km, updated slowly; fine for segment distances.

## CAN buses in the E87 (research 2026-12-04)
| Bus | Speed | Physical layer | Carries | Transceiver |
|-----|-------|----------------|---------|-------------|
| K-CAN (body) | 100 kbps | Low-speed fault-tolerant, ISO 11898-3 | CAS terminal status, KOMBI (odometer, range, tank level), climate, doors, lights; DME/DSC data gatewayed from PT-CAN by junction box (e.g. RPM, injection/fuel rate) | TJA1055 family – standard HS transceivers (MCP2551, TJA1050, SN65HVD230) are NOT reliable here |
| PT-CAN (powertrain) | 500 kbps | High-speed, ISO 11898-2 | DME, DSC, EGS, EKP | 3.3 V HS transceiver (SN65HVD230 / TJA1051T/3) |
| F-CAN (chassis) | 500 kbps | High-speed | Steering angle sensor (SZL) ↔ DSC | not needed |
| MOST | optical | – | audio/infotainment | not needed |
| OBD (pre-03/2007) | K-line | – | diagnostics | debugging only |

PT-CAN not needed: the fuel-consumption counter is forwarded to K-CAN.

## Tap point used for prototyping (2026-12-20)
- Radio quadlock: pin 11 = K-CAN H (≈ 0 V), pin 9 = K-CAN L (≈ 5 V), pin 12 = GND, pin 15 = permanent 12 V (KL30).

## Behind the glovebox – what to expect (research 2026-12-09)
- Junction box = interior fuse box + JBE (Junction Box Electronics, the central gateway K-CAN/PT-CAN/D-CAN). Sits behind the glovebox under the instrument panel; JBE is the module clipped to the bottom of the fuse box, its harness plugs are behind/under it.
- Fuse side is reachable through the glovebox (fuse cover at the back). Reaching the JBE plugs/harness comfortably means removing the glovebox (TIS: "remove right glovebox with housing").
- Wire colours (E8x/E9x, verify on the car):
  - K-CAN: twisted pair, High = orange/green (OR/GN), Low = green (GN).
  - PT-CAN: twisted pair, High = blue/red, Low = red (500 kbps) – don't confuse.
- JBE has several K-CAN High/Low pins (bus branches pass through it), e.g. on E9x the KOMBI K-CAN goes to JBE X14272 pin 29 (OR/GN) / 31 (GN). E87 connector/pin numbers: check in ISTA/wiring diagram for the VIN.
- Confirm with multimeter (ignition on): K-CAN H ≈ 0–0.3 V, K-CAN L ≈ 4.7–5 V, both fluctuating; PT-CAN ≈ 2.5 V on both.
- No 120 Ω termination on the tap (K-CAN terminates per module).
- Twisted pairs of other colours exist (airbag, speakers) – go by colour + voltage.

## Hardware notes – TJA1055T (non-/3)
- VCC 5 V (regulator + 100 nF), BAT from KL30 12 V.
- RTH → CANH and RTL → CANL termination resistors per datasheet (~1 kΩ for a single node).
- Logic is 5 V: all of RXD, ERR (outputs) and TXD, EN, STB (inputs) go through the TXS0108E shifter module (LV = A side 3.3 V, HV = B side 5 V, OE high, common GND).
- Breadboard as built (2026-12-20) is drawn in `hardware/fuelsplit.kicad_sch`: 38-pin USB-C DevKit
  with an ESP-32U module (IPEX antenna socket – needs an external antenna), Kamami KAmodTXS0108,
  LM2596S-ADJ module at 5.1 V feeding one 5 V rail (DevKit 5V pin, VCCB, TJA1055 VCC).
- PCB protection (2026-12-21), only parts already at home: series 1N4007 on the 12 V input
  (reverse polarity, ~0.8 V drop, load < 0.2 A). No TVS in stock – LM2596 is rated 40 V input;
  a TVS (e.g. SMBJ/P6KE 24–26 V) would be the next addition. Fuse lives in the fuse tap (1–2 A).
- PCB rev B (2026-12-22, review of rev A): 99.5 mm wide; DevKit outline corrected (~48 mm, not 58) and USB-C moved
  to the board edge; buck pins on the breadboard grid with oversize holes; C1/C2 next to the TJA1055 supply pins;
  GND through pours + stitching vias; TJA1055 BAT series resistor 220 Ω → 1 kΩ (NXP AH0801: 1–2 kΩ).
- SO-14 → DIP adapter board for prototyping.
- VCC from the ESP32 devkit 5V pin is only ~4.7 V (diode) – use a step-down at ~5.1 V instead.

## Prototype pin map
| ESP32 | Shifter | TJA1055T pin |
|-------|---------|--------------|
| GPIO17 (TWAI TX) | LV1→HV1 | 2 TXD |
| GPIO16 (TWAI RX) | LV2←HV2 | 3 RXD |
| GPIO21 | LV3←HV3 | 4 ERR (active low) |
| GPIO18 | LV4→HV4 | 5 STB (active low) |
| GPIO19 | LV5→HV5 | 6 EN |

Other TJA1055 pins: 1 INH open, 7 WAKE via 10 kΩ to BAT, 8 RTH–1 kΩ–11 CANH, 9 RTL–1 kΩ–12 CANL, 10 VCC 5 V + 100 nF, 13 GND, 14 BAT 12 V + 100 nF.
Transceiver modes: STB=H EN=H normal; STB=H EN=L power-on/listen-only (TX disabled); STB=L EN=H go-to-sleep; STB=L EN=L sleep.
Known issue: GPIO18 → LV4 link measured broken on 2026-12-13 (STB held high by shifter pull-up) – fix before using sleep mode.

## One-time setup per person
1. Join car Wi-Fi once, open the page (captive portal pops it up), "Osoby i telefony" → name →
   "Dodaj telefon" (the page shows the steps and a countdown; the form is hidden while pairing, so
   it cannot be sent twice).
   (Serial alternative: `!pair [id] [name]`.) iPhone (2026-12-20): connects but waits for the
   peripheral to ask for pairing, so the ESP32 sends a Security Request 1 s after the connection;
   "FuelSplit" is under "Other devices" in its Bluetooth settings.
2. ESP32 opens a short BLE pairing window (120 s): it advertises as a BLE keyboard "FuelSplit"
   (HID is a device class both Android and iOS pair from system settings, no app). The phone
   pairs ("Just Works", bonding, LE Secure Connections) and hands over its IRK in key
   distribution; the ESP32 stores it in `people.bin` and deletes the bond right away.
   Bluedroid stores keys LSB-first – verified with the first real phone (2026-12-20): the
   reversed IRK resolves the phone's connection RPA. The firmware reads the IRK from
   `esp_ble_get_bond_device_list()` itself: `BLE.getPeerIRK()` (Arduino-ESP32 4.0) compares
   addresses including their type and builds bonded ones as Public, so it never finds a phone
   connecting with a random address. If a bond exists but enrollment did not finish:
   `!bonds RPA` shows it, `!adopt ID RPA NAME` registers it. `!trace S` lists every advertiser.
3. Phone "forgets" the ESP32 Bluetooth device (IRK stays valid; avoids auto-reconnect, esp. if a keyboard/HID profile is used for pairing on Android).
4. Turn OFF Auto-Join (iOS) / Auto-connect (Android) for the car Wi-Fi, so phones never silently join a no-internet network.
5. Optional: Add to Home Screen.

## Day-to-day
- Recognition: passive BLE scanning only, nothing to do on the phone (Bluetooth must be on).
- Wi-Fi joined manually only to enter a refuel amount or check balances; captive portal opens the page automatically.
- Hotspot "FuelSplit" (WPA2, random 10-char password generated at first boot in
  `/littlefs/wifi.txt`, `!wifi` shows it, `!wifi pass NEW` changes it). In the car it runs while the
  key is in or a trip is open, plus 10 min after (and 10 min after boot), up to 30 min while a
  phone is connected; `env:replay` keeps it on.
  Max 3 phones at once. While a phone is connected the ESP32 also scans for phones, so people can
  check on the page that theirs is detected.
- The hotspot runs on ESP-IDF directly (`apStart()` in main.cpp), not Arduino's `WiFi` class:
  Arduino inits the driver with 32 dynamic RX + 32 dynamic TX buffers (~1.6 KB each) and a second
  `esp_wifi_init()` fails in IDF 6.1. Ours: 4 static + 8 dynamic RX, 8 dynamic TX, BA window 6
  (the counts Arduino's Matter library uses). Own DNS responder (a non-blocking UDP socket polled
  from `loop()`; Arduino's DNSServer started an AsyncUDP task) and own non-blocking HTTP server
  (3 connections; Arduino's WebServer served one at a time and waited 5 s on idle preconnects).
- Wi-Fi and Bluetooth share one radio. While the page is loading, name requests are not started
  (a miss blocks the radio ~5 s, the page then took up to 10 s) and BLE scans at 30 ms / 300 ms.
  While the page is in use (a request in the last 20 s) nobody goes absent
  (`PresenceTracker::hold`): with heavy page use, a phone lying next to the ESP32 stopped
  answering name requests and its adverts were missed, and it went absent after 75 s. The absence clock
  restarts when the page is closed. Cost: someone who leaves while the page is in use is marked
  absent only after that. The page polls `/api/state` every 8 s, and not at all while hidden;
  name requests may start 1 s after the last request, so they get ~7 s of quiet radio.

## Web page and settlement (step 5, 2026-12-20)
- Page `include/web_page.h` (one HTML file, no external resources, Polish), API `include/webapi.h`
  (Arduino-free; `tools/web_host.cpp` serves the same API on the PC for testing), balances
  `include/ledger.h`. Captive portal: DNS answers every name with 192.168.4.1, unknown URLs → 302.
- **Payment split:** the amount paid at refuel k is split by the fuel burnt in tank k−1 (between
  refuel k−1 and k), largest-remainder rounding, exact to the grosz; the payer is credited the whole
  amount. Balance = paid − share; balances sum to 0 except "nieznani" (unknown segments) and "bez
  podziału" (payment with no fuel burnt before it).
- Corrections are append-only records (`trips.bin`), the last one wins: `REC_PAYMENT` (amount 0 =
  delete), `REC_ASSIGN` (people of any finished segment; reassigning "Unknown" or fixing a wrong
  detection), `REC_UNREFUEL` (delete / restore a refuel: false detection or a manual one added by
  mistake – its tank's fuel counts to the previous tank, its payment is ignored), manual refuel
  (`REC_REFUEL` with `manual=1`, only with no trip open, optionally with its payment), `REC_SHARE`
  (payment split equally among chosen people – for a refuel with nothing burnt before it).
- Page layout (redesign 2026-12-20, mockup `fuelsplit_redesign_timeline.html`): transfers to enter
  in Tricount (fewest transfers, computed in the browser), boxes for what waits for a decision
  (unsplit payment → "Podziel równo"/"Wybierz osoby", unknown trips → assign, refuel without an
  amount), balance bars, "Wpisz tankowanie" (amount for the newest unpaid refuel, or a new manual
  one), tank history as a timeline: each refuel with its split and the trips it pays (last 40
  segments + older unknown ones). Edits in bottom sheets (close: swipe down, ✕, tap outside, Esc).
  Dark theme only. Android's captive-portal window has a native pull-to-refresh that reloads the
  page when it is scrolled to the top: opening a sheet scrolls the page 1 px down (body is 2 px
  taller than the screen), so swiping a sheet down does not reload.
- Removing a person retires the id (bit 7 of `idAddrType`): never reused, history keeps the name.
- ESP32 memory: what counts is the 8-bit heap (`heap_caps_get_free_size(MALLOC_CAP_8BIT)`):
  `ESP.getFreeHeap()` also counts ~20 KB of IRAM that only 32-bit accesses can use.
  - The first phone tests crashed with out-of-memory aborts inside the BLE library. The core dump
    is in flash: `esptool read_flash 0x3F0000 0x10000`, then `esp-coredump`.
  - Allocation failures are logged (`# ALLOC FAILED`).
  - API calls get 503 below 6 KB largest block / 10 KB free, and new connections are refused
    below 12 KB.
  - BLE scanning pauses below 10 KB (resumes above 16 KB). `std::bad_alloc` is caught and every
    request is capped.
  - The BLE controller filters duplicate adverts (`scan_duplicate`, scan restarted every 5 s): the
    library keeps a vector per advert and ran out of memory at ~6.5 adverts/s.
  - The page is served gzipped (`tools/embed_page.py`, a PlatformIO pre-script →
    `include/web_page_gz.h`, git-ignored): 27.6 KB → 9.8 KB.
  - Measured 8-bit heap with the hotspot on: 28 KB → 35 KB (own DNS, TWAI queue 256 → 64) → 42 KB
    (small Wi-Fi buffers). With a phone using the page: ≥ 25 KB, 0 out-of-memory.
  - `/api/state` ≈ 1.1 KB, ~10 ms.

## Why not a PWA / Web Bluetooth
- Safari on iOS has no Web Bluetooth, and web pages can't advertise BLE anyway → detection must be done by the ESP32 scanning.
- A PWA needs HTTPS for its service worker; the ESP32 serves plain HTTP on a local IP, and an HTTPS-hosted PWA can't call it (mixed content). The page served by the ESP32 is offline by nature.

## Presence / segment logic
- Scan BLE while the key is in (terminal != off) or a trip is open; resolve rotating addresses against stored IRKs.
- Phone counts as present after 2 sightings, absent after ~60–90 s unseen (hysteresis).

Implemented in `include/ble_presence.h` + `include/app.h` (2026-12-20):
| Rule | Value / behaviour |
|------|-------------------|
| Scan | Passive (no scan requests - phones never see the ESP32), interval 100 ms / window 90 ms, no duplicate filter (every advert is a sighting), restarted every 60 s; adverts go from the BT task through a 64-entry queue to `loop()` |
| Resolve | RPA (top bits 01): `ah(IRK, prand) == hash`, AES-128 in software (~1 per registered person per new address); results cached for 64 addresses (also misses: foreign devices). Identity address matched too |
| Arrive | **2 sightings** with RSSI ≥ **−110 dBm** within **60 s**; effective at the *first* sighting |
| Leave | **75 s** without a sighting; effective at the *last* sighting |
| Segments | Presence changes go to `TripTracker::setPresence(mask, effectiveT)` → debounce 30 s from the effective time, split back-dated via a 240 s fuel/odometer history (1 entry / s) |
| Registry | Max 32 people, `people.bin` (64-byte records, magic + CRC32), written via tmp + rename |
| Poll | Classic BT remote name request to each registered phone with a public identity address (`PhonePoller`): present phones every **20 s**, after a first answer **5 s**, absent ones every **30 s**; one request at a time (a miss blocks ~5.1 s of radio time, an answer takes 0.1–2 s). An answer counts as a sighting. Only while scanning (key in / trip open). The ESP32 stays non-connectable / non-discoverable on Classic BT |
| Silent phones | A phone that has never answered after 3 requests is asked only every **300 s** (iPhones never answer name requests; found by their adverts) |
| Page in use | Nobody goes absent while the web page is used (see "Web page and settlement") |
| Time base | Frame time: `esp_timer` in the car, log time in replay |

Measured with the Samsung A55 (2026-12-20, desk): present 12 s after scanning started; Bluetooth
off → no answers, absent 75 s after the last sighting; Bluetooth on → present within 1 s (advert
burst), then 12/12 answers in 0.4–0.6 s. Name requests are active radio traffic (not passive) –
Bluetooth only, never the car bus.

Synthetic BLE scenarios (`ble_city`, `ble_multi` in gen_log.py) model per-phone advertising
intervals with jitter, Android-like silent gaps of 10–45 s, 5 % adverts too weak, RPA rotation
every ~15 min, 4 foreign devices and a registered phone walking past once (must not count).
- Segment cost = litres × price of current tank; split equally among the set, or "Unknown" if empty.

Implemented in `include/trips.h` (2026-12-20):
| Rule | Value / behaviour |
|------|-------------------|
| Trip | One engine run: opens at the first 0x1D0 counter increment (cranking fuel included) or the running edge; closes on engine stop, or 10 s without fuel after a start that never ran |
| People | Bitmask, bit i = registered person i (max 32); 0 = Unknown. Several present → fuel split equally (remainder µl to lowest bits, exact) |
| Split | Presence change must hold **30 s** (debounce); the split is back-dated to the moment of the change (fuel/odometer snapshot taken then). A change still pending at engine stop does not split |
| Grace | Changes within **90 s** of trip start relabel the first segment instead of splitting (phones are found after the start) |
| Tank | Counter of refuels seen (0 = tank before the first detected refuel); each segment stores its tank number, cost = litres × price of that tank |
| Odometer | 0x330 snapshot at boundaries: 1 km resolution, up to 10 s old |
| Storage | LittleFS (`spiffs` partition, 896 KB with `huge_app.csv`) at `/littlefs`: `trips.bin` append-only log of 48-byte records (magic + CRC32, segments and refuels); `open.bin` checkpoint of the open segment, replaced atomically (write tmp + rename) every **10 s** (30 s until the KL15 decision) |
| Power loss | On boot the checkpoint is appended as a "recovered" segment; at most ~10 s of fuel lost. With KL15 power this happens at **every** engine stop: the trip ends as a recovered segment on the next boot. Torn appends are skipped by resyncing on magic + CRC |
| Not persisted | Current presence (BLE re-detects after reboot, grace covers it); pending changes |

Measured on the ESP32 (replay, 2026-12-20): a LittleFS append / checkpoint blocks for up to
~125 ms. UART and TWAI ISRs are not in IRAM (Arduino sdkconfig), so during a write the UART FIFO
(128 B) and the TWAI RX FIFO (64 B ≈ 5 frames) overflow. In the car this means a few lost K-CAN
frames per write (~1 per 10 s while driving) – fuel is unaffected because 0x1D0 is a cumulative
counter. After a UART FIFO overflow the ESP32 sometimes re-delivers the last ~128 bytes
(duplicate lines, valid CRC) - a duplicated 0x1D0 would be counted twice. Replay protects itself
with a CRC per line and drops frames that are not newer than the previous one. If frame loss ever matters: fewer writes,
or a custom sdkconfig with CONFIG_TWAI_ISR_IN_IRAM (ESP-IDF / Arduino as a component) - a
separate task does not help, the flash write disables the cache for the ISR on both cores.

## Risks to test early
- Android phones advertise BLE less consistently than iPhones → test each friend's phone.
- New phone / factory reset → re-register.
- Old Philips-branded TJA1055T stock → keep 2–3 spares.

## Partitions
`huge_app.csv` since step 4 (2026-12-20): Bluedroid brings the app to 1.19 MB (90 % of the
default 1.25 MB slot), Wi-Fi + web server will not fit. 3 MB app, **no OTA**, 896 KB LittleFS
(≈ 18 000 records). Changing the partition table wipes LittleFS.

## Power supply (decision 2026-12-20)
Power from ignition (KL15) through a mini fuse tap, instead of permanent 12 V + deep sleep with
wake on CAN:
- Deep sleep would need the GPIO18 fix, TJA1055 INH wired to a wake pin (12 V → divider) and
  sleep logic. The DevKit board (AMS1117 regulator, CP2102, LED) and the 12→5 V step-down would
  still draw an estimated several mA, not measured, so hardware changes would be needed too. Today
  the board draws ~40–60 mA with the car off (~1–1.5 Ah a day).
- The radio here works without the key (its own mode on KL30), so no KL R wire was found; a KL R
  fuse would let the ESP32 close the trip itself, KL15 does not.
- Consequences: no clean shutdown – power goes with the engine, so the last segment is recovered
  from the 10 s checkpoint on the next boot (≤ 10 s of fuel lost, hundredths of a litre at
  idle). The page only works with the key in position 2 (ignition on, engine off is enough), so
  the refuel amount is entered before the key comes out, or at the next start. A cranking dip may
  reboot the ESP32 (~2 s); the 90 s grace at trip start covers it.
- Refuel with the power off: the tank level is stored with every segment and checkpoint
  (`Segment.tankL`) and compared after boot. 0x330 comes only every ~10 s, so for 60 s after the
  first one the jump counts with the engine already running too; the open segment then moves to
  the new tank. Until 2026-12-24 the level was only in RAM and such a refuel was missed.
- Fuse tap: a KL15 fuse (0 V in key position 1, 12 V in position 2), 1–2 A fuse on the ESP32
  branch, tap oriented so both circuits stay fused.
- An unpowered TJA1055 does not disturb K-CAN while the bus is still awake after the ignition is off
  (confirmed in the NXP datasheet, features list, 2026-12-22; still watch for it in the car).

## Open items
- Advert rate of each phone (`!trace`). Samsung A55 (2026-12-20, 10 cm from the ESP32): locked =
  ~2 adverts/s, gaps ≤ 3.4 s, one RPA for > 5 min, but only **−90…−103 dBm** (other devices in the
  room −65); unlocked = sparser, several RPAs per minute. The RSSI threshold was lowered from −90
  to −110 for it. In the car (phone in a pocket, ~1 m) it may drop below the ESP32's sensitivity –
  test there first.
- iPhone (2026-12-20, desk): never answers Classic BT name requests, but its resolvable adverts
  are caught (−77…−80 dBm); present/absent on the desk worked (absent from the next room).
- **Samsung A55, 3-min trace with Bluetooth off/on (2026-12-20):** IRK-resolvable adverts come
  only in bursts (user interaction, Bluetooth switched on: 3–94 adverts, then silence; 90 s with
  none → absent). The phone's steady beacons (~3/s, −73…−84 dBm, the strongest of the phone) use
  **non-resolvable** private addresses rotating every ~30–40 s, by design not linkable to an IRK
  (likely Find My Device / SmartThings Find). An earlier steady RPA (2 min at 2/s) stopped later.
  → Passive IRK resolution alone is not reliable for this Android phone. **Decision (2026-12-20):
  poll each phone over Classic BT** (remote name request to its public identity address from
  pairing) in addition to the passive scan – no app, works for Android and iOS; rejected: a
  beacon app per phone (Android kills background apps, everyone has to install it).
- Calibrate 0x1D0 counter units (counts → litres) refuel-to-refuel; confirm 0x330 byte 3 litres during a refuel.
- Speed / distance (0x1A6) needs a drive.
- Log a real drive + a refuel to extend the replay test set.
- Fix GPIO18 → LV4 (STB control) before sleep-mode work.
- Get E87 JBE connector view / K-CAN pin numbers from ISTA (or a VIN-based wiring diagram) before de-pinning anything.
