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

## Troubleshooting history (for reference)
- Bench self-test passed but car showed 0 frames with the transceiver in listen-only mode
  (EN=L). Normal mode (EN=H) + TWAI listen-only works.
- In normal mode ERR LOW = bus fault detected; disconnecting CAN L produced a few bus errors.
- DMM Hz mode is a quick way to see traffic: ~1–2.5 kHz readings on CAN H / CAN L when active.
- The DevKit 5V pin gives ~4.7 V – below TJA1055 VCC minimum (4.75 V).
