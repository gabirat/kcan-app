# Car test sessions – checklist and lessons

The car is parked outdoors (no garage). Sessions must be short, planned, and battery-safe.

## Logging setup
- Logger firmware: TJA1055 normal mode (STB=H, EN=H), TWAI listen-only, 100 kbit/s, candump
  output over USB at 921600 baud. In PlatformIO: `monitor_speed = 921600`,
  `monitor_filters = log2file` → `platformio-device-monitor-*.log` in the project folder.
- Markers: any key typed in the monitor inserts `# MARK <key>`. Check that the monitor window
  has keyboard focus – on 2026-12-20 no markers reached the ESP32.
- Tap: radio quadlock pin 11 = CAN H, pin 9 = CAN L, pin 12 = GND, pin 15 = permanent 12 V.
- Power: 5.1 V step-down (from pin 15 or a LiPo 3S tap) for ESP32 5V pin + shifter HV + TJA1055
  VCC; BAT 12 V via 220 Ω. All grounds common. Board stays powered with the car off → unplug
  when leaving.
- Connect order: power the logger, then GND → CAN L → CAN H. The first seconds after the bus
  wakes may show ERR LOW and no frames; it settles by itself.

- With `env:car` (2026-12-24): `.venv/Scripts/python tools/car_log.py` on the laptop records all
  frames to `car-logs/` while the trip tracking runs as usual; typed text + Enter = marker.

## Battery protection (car battery drained to 9 V on 2026-12-12)
- Measure before starting: ≥ 12.4 V. Stop below ~12.2 V with engine off.
- Doors closed, interior light off; keep engine-off time short; record mostly with the engine
  running. Bring a jump starter if available.
- Idling while parked in a built-up area > ~1 min can be fined in Poland – keep it reasonable.

## Marker sequence (parked session)
| Key | Action |
|-----|--------|
| 1 | start: car locked, bus asleep |
| 2 | unlock |
| 3 / 4 | driver door open / closed |
| 5 | key inserted |
| 6 | ignition on (START without clutch) |
| p | dashboard photo (odometer, range, consumption, fuel gauge) – start and end |
| 7 | engine started |
| 8 | idle steady ~3 min |
| a / b / c | hold ~1500 / ~2500 / ~3500 rpm for ~30 s |
| 9 | rev blips |
| e / r | heating/A-C on / off |
| o / k / l | engine off / key out / locked (log until bus asleep) |

## Still to record
- A drive of a few km (odometer ticking, speed/distance IDs, counter at load and wrap-around).
- A refuel with the logger running (0x330 byte 3 jump) and the receipt litres (counter
  calibration needs two refuels: litres pumped vs. counter delta since the previous fill).

## Still to test – presence (firmware `env:car`, flash before leaving)
Run `pio device monitor`; `!poll log` prints every name request, `!people` the state.
- [ ] Samsung A55 in a trouser pocket / bag, ESP32 at the radio (later: behind the glovebox):
      do name requests still get answers, arrival within ~30 s of key in?
- [ ] `!trace 120` in the car: advert RSSI of the A55 at ~1 m (on the desk −90…−103 dBm at 10 cm).
      Those desk values were taken **without an antenna** (ESP-32U has only an IPEX socket). Connect
      the supplied antenna (IPEX → SMA pigtail + 2.4 GHz rod) first: RSSI will rise by roughly
      20–40 dB, so re-measure inside vs. just outside the car and raise `minRssi` (now −110) to
      keep phones outside the car from counting.
- [ ] Leaving: phone taken out of the car (key still in) → absent ~75 s after the last answer.
- [ ] Two phones in the car at once (second person enrolled with `!pair`).
- [x] An iPhone (desk, 2026-12-20): enrolled from the page (Security Request), detected by its
      adverts, never answers name requests. Open: detection in the car (pocket, ~1 m).
- [ ] A friend's phone nearby outside the car (parked, key in): does it count as present? Range
      of name requests through the car body.
- [ ] Wi-Fi hotspot + BLE scan + name requests at the same time (coexistence): page open on a
      phone while driving, presence still detected? `!wifi` shows heap (min) and out-of-memory.
      Desk (2026-12-20): with heavy page use the phone stopped answering, so presence is now held
      while the page is in use. In the car: does someone who arrives while the page is open get
      detected? Occasional page loads still hang for several seconds.
- [ ] KL15 supply (decision 2026-12-20, fuse tap):
  - [ ] find the fuse with the multimeter: 0 V in key position 1, 12 V in position 2;
  - [ ] cranking: does the ESP32 reboot (`# reset reason` at boot)? Presence still right after the
        start?
  - [ ] engine off: next boot shows a "recovered" segment with the end of the trip (`!dump`);
  - [ ] ignition on, engine off: hotspot + page work, a refuel amount can be entered;
  - [ ] K-CAN still fine for the other modules after the ignition is off, with the ESP32
        unpowered (no errors on the dashboard / radio).
- [ ] Refuel with the ESP32 unpowered: detected within ~10 s of the next power-up?
- [ ] Web page in the car: captive portal pops up (Android + iPhone), a real refuel detected and
      shown, payment entered, balances.
- [ ] Phone on the hotspot (desk, 2026-12-20): detected only ~140 s after scanning started (name
      requests unanswered at first), some page requests took up to 2.9 s (radio shared with name
      requests?). Check in the car with the key in: arrival time, page speed.
- [ ] Captive-portal window (Android): swiping a sheet down must not reload the page (fixed by
      a 1 px scroll, not verified on a phone yet).

## Troubleshooting history (for reference)
- Bench self-test passed but car showed 0 frames with the transceiver in listen-only mode
  (EN=L). Normal mode (EN=H) + TWAI listen-only works.
- In normal mode ERR LOW = bus fault detected; disconnecting CAN L produced a few bus errors.
- DMM Hz mode is a quick way to see traffic: ~1–2.5 kHz readings on CAN H / CAN L when active.
- The DevKit 5V pin gives ~4.7 V – below TJA1055 VCC minimum (4.75 V).
