# CLAUDE.md – fuel-splitter firmware (kcan_app)

## What this is
An ESP32 device for a **BMW E87 116i (2006)** that friends share. It tracks **who is in the car**
(BLE detection of registered phones) and **how much fuel was used** (from the car's K-CAN bus),
so fuel costs can be split fairly. Balances are shown on a web page served by the ESP32 over its
own Wi-Fi hotspot; settling happens outside the device (Tricount).

Owner: Gabriel (product owner by trade, comfortable with code, learning ESP32/embedded).
Explanations can be technical; keep answers concise. Conversation language with the owner may be Polish or English.

Full decision log, decoded CAN IDs and hardware notes: **`docs/decisions.md`** (read it before
changing decoding or architecture). Car test-session checklist: `docs/car-sessions.md`.

## Golden rules
- **Never transmit on the car's bus.** TWAI must stay in `TWAI_MODE_LISTEN_ONLY`. No ACKs, no
  error frames, no diagnostic requests. (The TJA1055 itself runs in normal mode – see below –
  so listen-only safety comes from the ESP32 CAN controller.)
- Keep `include/*.h` (carcore, trips, tripstore_file) free of Arduino/ESP-IDF dependencies so
  they build on the PC too.
  Hardware-specific code lives in `src/`.
- Any new decoding must be verified against a real log in `logs/` (host test or replay), not
  only against community docs for other BMW models.
- In the car the ESP32 will be powered from ignition (KL15, fuse tap), not permanent 12 V
  (decision 2026-12-20): zero draw when parked, but power is cut the moment the engine stops –
  never assume a clean shutdown (open segment checkpointed every 10 s, recovered on boot).
  The prototype still taps permanent 12 V at the radio: unplug it when leaving the car.

## Hardware
- ESP32-WROOM-32 DevKit (CP2102), Arduino framework via PlatformIO.
  Arduino-ESP32 4.0 (IDF 6.1), built-in BLE library on Bluedroid; partitions `huge_app.csv`
  (3 MB app, no OTA, 896 KB LittleFS).
- CAN transceiver: **TJA1055T** (ISO 11898-3 low-speed fault-tolerant, 5 V) on a DIP adapter,
  BSS138 level shifter between 5 V transceiver and 3.3 V ESP32.
- K-CAN: 100 kbit/s. Tapped at the radio quadlock: pin 11 = CAN H, pin 9 = CAN L, pin 12 = GND,
  pin 15 = permanent 12 V.

| ESP32 | Shifter | TJA1055T |
|-------|---------|----------|
| GPIO17 (TWAI TX) | LV1→HV1 | 2 TXD |
| GPIO16 (TWAI RX) | LV2←HV2 | 3 RXD |
| GPIO21 | LV3←HV3 | 4 ERR (active low; meaningful only in normal mode) |
| GPIO18 | LV4→HV4 | 5 STB (active low) |
| GPIO19 | LV5→HV5 | 6 EN |

- TJA1055 must run in **normal mode (STB=H, EN=H)**; its listen-only mode (EN=L) never received
  frames in the car.
- VCC 5.1 V from a step-down (the DevKit 5V pin gives only ~4.7 V); BAT 12 V via 220 Ω.
- Known HW issue: GPIO18 → LV4 link was measured broken (STB held high by shifter pull-up).
  Only matters for transceiver sleep / wake-up, which the KL15 supply makes unnecessary.

## Decoded K-CAN (verified on this car, log 2026-12-20)
| ID | Bytes | Meaning |
|----|-------|---------|
| 0x0AA | 4–5 LE / 4 | RPM (0xFFFF = invalid / ignition off), 10 Hz |
| 0x130 | 0 | Terminal: 0x00 off, 0x40 key in, 0x41 KL R, 0x45 KL15 ignition, 0x55 cranking |
| 0x1D0 | 0 | Coolant °C = value − 48 |
| 0x1D0 | 4–5 LE | **Fuel consumption counter**, mod 65536, 10 Hz. 0 before start, counts while running, freezes at engine off, **resets to 0 ~6 s after engine off**. Units assumed µl (to be calibrated refuel-to-refuel) |
| 0x330 | 0–2 LE | Odometer km (matches dashboard), every ~10 s |
| 0x330 | 3 | Fuel in tank, litres (likely) – planned refuel detection |
| 0x330 | 6–7 LE >> 4 | Range km (matches dashboard) |
| 0x349 | 0–1, 2–3 LE | Two fuel-level sender raw values (noisy) |
| 0x380 | 0–6 | Last 7 VIN chars, ASCII |

Not yet verified (needs a drive): speed / distance (0x1A6 is a candidate).

## Code layout
```
include/carcore.h     Frame struct, candump/presence line parsers, CarDecoder (state + events). Arduino-free.
include/trips.h       TripTracker: trips, segments per set of people, tanks; record format; TripStore API
include/tripstore_file.h  TripStore on stdio files (ESP32: LittleFS at /littlefs; PC: any dir)
include/ble_presence.h    AES-128 / RPA resolution, PeopleRegistry (+ people.bin), PresenceTracker, PhonePoller. Arduino-free.
include/app.h         FuelApp: decoder + trips + people + presence wired together (ESP32 and host_test)
include/ledger.h      Balances: payment split by fuel since the previous refuel, corrections. Arduino-free.
include/webapi.h      Web API (JSON) over FuelApp + store; include/web_page.h = the page. Arduino-free.
include/tripstore_mem.h   In-memory TripStore (PC tools and tests)
src/main.cpp          ESP32 entry: TWAI (env:car) / USB serial (env:replay) frames, BLE scan,
                      phone enrollment (!pair), hotspot (ESP-IDF, small buffers) + own DNS/HTTP
                      server, serial commands -> FuelApp
tests/ble_test.cpp    Unit tests for ble_presence.h (FIPS-197 + Bluetooth ah vectors, tracker timing)
tests/ledger_test.cpp Unit tests for ledger.h (split, rounding, corrections, deleted refuels)
tools/embed_page.py   PlatformIO pre-script: gzips web_page.h -> include/web_page_gz.h (git-ignored)
tools/web_host.cpp    The web page + API on the PC (WSL), fed from a log: fastest way to work on the UI
tools/replay.py       Streams a candump log to the ESP32 (env:replay) over USB at N× speed
tools/host_test.cpp   Runs CarDecoder over a log on the PC (fastest feedback loop)
tools/gen_log.py      Synthetic scenario logs (drive, multi-start, refuel, wrap) + ground-truth JSON
tools/check_synthetic.py  Generates all scenarios, runs host_test, compares with the ground truth
tools/check_esp32.py  Same scenarios replayed into the real ESP32 (env:replay) + real reboot test
logs/                 Real K-CAN captures from the car (candump format) = test fixtures
docs/                 Decisions, decoded IDs, hardware notes, car-session checklist
```

## Build / run
PlatformIO (installed on the owner's Windows PC, VS Code extension; CLI `pio` may need
`%USERPROFILE%\.platformio\penv\Scripts` on PATH).

Python tools run from the project venv (`.venv`, git-ignored; ESP32 DevKit = COM5 on the owner's PC):
```bash
python -m venv .venv && .venv/Scripts/python -m pip install -r tools/requirements.txt
```

```bash
pio run -e replay                       # build replay firmware (default env)
pio run -e replay -t upload             # flash it
.venv/Scripts/python tools/replay.py logs/2026-12-20_parked_coldstart_revs.log --port COM5 --speed 8 --wipe --dump
.venv/Scripts/python tools/check_esp32.py --port COM5   # synthetic scenarios on the ESP32, ~12 min
pio run -e car -t upload                # firmware for the car (real K-CAN)
pio device monitor -b 921600            # serial monitor (close it before replay.py)
# in the monitor: !pair 0 Gabriel -> pair "FuelSplit" in the phone's Bluetooth settings; !people
```

Host test (needs g++ – on Windows e.g. MSYS2/MinGW or WSL):
```bash
g++ -std=c++17 -O2 -Iinclude tools/host_test.cpp -o host_test
./host_test logs/2026-12-20_parked_coldstart_revs.log
```
Expected for that log: ignition sequence 00→40→41→45→55→45→41→40→00, engine run ≈ 0.2167 L,
total 0.2177 L, odo 238109, range 591, tank 48–49 L, one segment (trip 1, Unknown, 0.217747 L).
Options: `--store DIR [--keep]` file store instead of memory, `--stop-at S` / `--start-at S`
simulate a power loss / reboot mid-log.

On the owner's PC g++ lives in WSL (`Ubuntu-24.04`). Synthetic scenarios (regression check of the decoder):
```bash
python3 tools/check_synthetic.py           # builds ./host_test if missing; expect 7/7 PASS
python tools/gen_log.py --all              # only write logs/synthetic/*.log (+ .expected.json) for replay
```
Synthetic logs model only the decoded IDs (0AA, 130, 1D0, 330); every other ID is looped from the
parked log. Never use them to verify new decoding. They carry `(t) presence MASK` lines, or (ble_*
scenarios) `(t) ble ADDR RSSI` adverts with RPAs from `# PERSON id irk name` header lines;
replay.py forwards both (persons as `!person`), `--wipe` / `--dump` manage the ESP32 store.
Rules in gen_log.py (DEBOUNCE_S, GRACE_S, SIGHTINGS_TO_ARRIVE, ARRIVE_WINDOW_S, ABSENT_AFTER_S,
MIN_RSSI) must match `TripConfig` (trips.h) and `PresenceConfig` (ble_presence.h).
BLE unit tests: `g++ -std=c++17 -O2 -Iinclude tests/ble_test.cpp -o /tmp/ble_test && cd /tmp && /tmp/ble_test`.
Ledger tests: `g++ -std=c++17 -O2 -Iinclude tests/ledger_test.cpp -o /tmp/lt && /tmp/lt`.
Web UI on the PC: `g++ -std=c++17 -O2 -Iinclude tools/web_host.cpp -o /tmp/web_host &&
/tmp/web_host logs/synthetic/refuel.log --store /tmp/wstore` → http://localhost:8080 (fake people
Ala…Ewa, registration completes after 5 s). On the ESP32: Wi-Fi "FuelSplit", password via `!wifi`,
http://192.168.4.1; `!api /api/state` calls the API over serial.

Status: decoder + trip tracker verified with the host test on the PC against the real log,
4 synthetic scenarios and a simulated power loss (2026-12-20), and on the ESP32 via replay
(real log at 8x = identical to host_test; check_esp32.py, incl. a real reboot with LittleFS recovery).

Replay link: replay.py adds a CRC to every line; the ESP32 drops damaged lines (`!stats`). Flash
writes (LittleFS) stall the UART and TWAI ISRs (not in IRAM in the Arduino sdkconfig) for up to
~125 ms, so a few lines / CAN frames are lost per write. Harmless for fuel (cumulative counter,
delta mod 65536) – but keep flash writes rare and never rely on every frame arriving.
`env:replay` and `env:car` build cleanly (2026-12-20; only warning: legacy TWAI driver deprecated
in Arduino-ESP32 3.x). Replay on the real ESP32 not yet re-run.

## Roadmap (next steps, in order)
1. ~~Build `env:replay` and `env:car`; run replay against the log, compare with host test output.~~ Done.
2. ~~Synthetic log generator~~ – done (`tools/gen_log.py`): from real frames, create scenarios that the
   parked log lacks – driving (odometer ticking), several engine starts, a +30 L refuel
   (0x330 byte 3 jump), counter wrap at high load. Use them as host-test fixtures.
3. ~~Trips & segments in core~~ – done (`include/trips.h`, rules in docs/decisions.md).
   Open: price per tank (REC_PRICE record, entered on the web page), tank 0 price.
4. ~~BLE presence~~ – done in core + firmware (2026-12-20): enrollment via `!pair` (BLE HID
   keyboard, IRK + identity address kept, bond deleted), passive scan with RPA resolution, plus
   Classic BT name-request polling of each phone (Samsung A55 sends resolvable adverts only in
   bursts). 2 sightings / 75 s. Verified on the desk with a Samsung A55 and an iPhone (adverts
   only; it never answers name requests); open: in the car.
5. ~~Web UI on the ESP32 hotspot (captive portal)~~ – done (2026-12-20): balances, refuel payments
   (split by fuel since the previous refuel), manual / deleted refuels, reassigning segments,
   registering / removing people, redesign (timeline, bottom sheets with swipe-to-close).
   Tested with an Android phone and an iPhone on the desk. Memory fixed: 8-bit heap ≥ 25 KB with
   a phone using the page; nobody goes absent while the page is in use. Open: in the car.
6. Power from ignition (KL15) instead of deep sleep (decision 2026-12-20, see docs/decisions.md):
   mini fuse tap on a KL15 fuse (0 V in key position 1, 12 V in position 2), 1–2 A fuse on the
   ESP32 branch; checkpoint every 10 s (done). Open: wire it, then the car-session checks in
   docs/car-sessions.md (reboot while cranking, recovery after engine off, page with ignition
   on and engine off), and confirm in the TJA1055 datasheet that an unpowered transceiver does
   not load the bus.

## Decisions (short)
Phones detected via BLE IRK (passive) + Classic BT name request to each phone's address (Android + iOS) · data offline on ESP32, plain web page
over its own Wi-Fi (no app, no Web Bluetooth/PWA) · fuel from DME counter 0x1D0 · powered
from ignition (KL15), no deep sleep · several phones present → split equally · refuel detected by tank jump,
amount entered on the web page · device only shows balances, settling in Tricount · final
mount behind the glovebox near the junction box · K-CAN only, never transmit.
