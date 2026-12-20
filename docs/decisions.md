# Fuel cost splitter – decisions (updated 2026-12-20)

Car: BMW E87 116i, 2006 (pre-03/2007 → K-line on OBD, no CAN on OBD port).

| # | Topic | Decision |
|---|-------|----------|
| 1 | Who's in the car | Phone detection over BLE using each phone's IRK (one-time pairing with ESP32), Android + iOS; fully passive afterwards |
| 2 | UI / data | Data offline on ESP32; plain web page served by ESP32 over its own Wi-Fi hotspot (no native app, no Web Bluetooth) |
| 3 | Fuel per trip | DME fuel-consumption counter from K-CAN: **0x1D0 bytes 4–5** (found 2026-12-20, see below) |
| 4 | Power | Constant 12 V (KL30 fuse tap) + deep sleep, wake on CAN activity |
| 5 | Several phones present | Travelling together → cost split equally among all detected phones |
| 6 | Fuel price | Device detects refuel (tank level jump); refueler enters amount paid on web page |
| 7 | Settlement | Device only displays balances; settling done externally in Tricount |
| 8 | Mounting | Hidden behind glovebox, near junction box (K-CAN, PT-CAN, fuse taps) |
| 9 | No phone detected | Segment assigned to "Unknown"; can be reassigned later on the web page |
| 10 | People change mid-trip | Trip split into segments; new segment whenever the set of detected phones changes (with debounce) |
| 11 | Seamlessness | One-time setup per person; recognition needs no Wi-Fi connection; Wi-Fi only joined on demand |
| 12 | CAN transceiver | Plain TJA1055T (SO-14; /3 not available locally) + BSS138 level-shifter module (5 ch: RXD, TXD, EN, STB, ERR) between 5 V transceiver and 3.3 V ESP32; K-CAN only. **Transceiver in normal mode (STB=H, EN=H), TWAI controller in listen-only** – transceiver listen-only mode (EN=L) never received in the car |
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
- Logic is 5 V: all of RXD, ERR (outputs) and TXD, EN, STB (inputs) go through the BSS138 shifter (LV = 3.3 V, HV = 5 V, common GND).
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
1. Join car Wi-Fi once, open the page (captive portal pops it up), tap "Register me", enter name.
   (Until the web UI exists: serial command `!pair [id] [name]`.)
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
- Optional: hotspot only active while ignition on.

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
| Storage | LittleFS (`spiffs` partition, 896 KB with `huge_app.csv`) at `/littlefs`: `trips.bin` append-only log of 48-byte records (magic + CRC32, segments and refuels); `open.bin` checkpoint of the open segment, replaced atomically (write tmp + rename) every **30 s** |
| Power loss | On boot the checkpoint is appended as a "recovered" segment; at most ~30 s of fuel lost (simulated: 0.07 L at motorway load). Torn appends are skipped by resyncing on magic + CRC |
| Not persisted | Current presence (BLE re-detects after reboot, grace covers it); pending changes |

Measured on the ESP32 (replay, 2026-12-20): a LittleFS append / checkpoint blocks for up to
~125 ms. UART and TWAI ISRs are not in IRAM (Arduino sdkconfig), so during a write the UART FIFO
(128 B) and the TWAI RX FIFO (64 B ≈ 5 frames) overflow. In the car this means a few lost K-CAN
frames per write (~1 per 30 s while driving) – fuel is unaffected because 0x1D0 is a cumulative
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

## Open items
- Advert rate of each phone (`!trace`). Samsung A55 (2026-12-20, 10 cm from the ESP32): locked =
  ~2 adverts/s, gaps ≤ 3.4 s, one RPA for > 5 min, but only **−90…−103 dBm** (other devices in the
  room −65); unlocked = sparser, several RPAs per minute. The RSSI threshold was lowered from −90
  to −110 for it. In the car (phone in a pocket, ~1 m) it may drop below the ESP32's sensitivity –
  test there first; iPhones still untested.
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
