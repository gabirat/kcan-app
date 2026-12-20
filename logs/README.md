# K-CAN captures

Real captures only. Synthetic logs go to `logs/synthetic/` (git-ignored, regenerate with
`python tools/gen_log.py --all`).

candump log format: `(seconds.micros) can0 ID#DATA`. Lines starting with `#` are logger
status lines. Timestamps are seconds since the logger booted.

## 2026-12-20_parked_coldstart_revs.log
Car parked, never moved. Captured with the TJA1055 in normal mode, TWAI listen-only, 100 kbit/s,
tapped at the radio quadlock. 94 524 frames, ~92 IDs, ~160 frames/s, rxMissed = 0.
Keyboard markers were not recorded – the timeline below is reconstructed from 0x130 / 0x0AA.

| Time (s) | Event |
|----------|-------|
| 30 | logging starts, terminal 0x00 (off) |
| 41.4 / 43.2 / 46.8 | key in (0x40) / KL R (0x41) / ignition KL15 (0x45) |
| 63.9 | cranking (0x55) |
| 65 | engine running, cold idle ~1090 rpm (coolant 6 °C) |
| ~200–235 | idle drops to ~875 rpm |
| 240–270 | hold ~1600 rpm |
| 275–300 | hold ~2500 rpm |
| 305–330 | hold ~3400 rpm |
| 335–345 | rev blips up to ~4700 rpm |
| 350–500 | warm idle ~805 rpm; heater to full + fans max, later heater mid + fans off |
| 502.7 | engine off (terminal 0x41) |
| 508.9 | fuel counter 0x1D0 resets to 0 |
| 515.0 / 516.3 | key position 0x40 / off 0x00 |

Dashboard at the time: odometer 238 109 km, range 591 km, fuel gauge ≈ 7/8.
Fuel counter total for the engine run: 217 747 counts (≈ 0.218 L if µl).
