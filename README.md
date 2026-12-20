# kcan_app – fuel splitter for a BMW E87

ESP32 device that listens to the car's K-CAN bus (fuel consumption, odometer, ignition) and
detects which friends' phones are in the car over BLE, so fuel costs can be split fairly.

- `env:car` – reads the real K-CAN (TWAI, listen-only) through a TJA1055T transceiver.
- `env:replay` – reads a recorded log streamed over USB by `tools/replay.py`, so the app can be
  developed at home without the car.

Quick start:
```bash
pio run -e replay -t upload
python -m venv .venv && .venv/Scripts/python -m pip install -r tools/requirements.txt
.venv/Scripts/python tools/replay.py logs/2026-12-20_parked_coldstart_revs.log --port COM5 --speed 8 --wipe --dump
```

Details, decoded CAN IDs and the roadmap: `CLAUDE.md` and `docs/decisions.md`.
