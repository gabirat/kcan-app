#!/usr/bin/env python3
"""Record K-CAN from the ESP32 (env:car) on a laptop, as a candump log.

    .venv/Scripts/python tools/car_log.py                 # finds the CP210x port itself
    .venv/Scripts/python tools/car_log.py --port COM5
    .venv/bin/python tools/car_log.py                     # macOS (port /dev/cu.usbserial-... )

Writes car-logs/<date>_<time>.log (git-ignored). While it runs, type and press Enter:
  any text   -> "# MARK text" in the log      !command -> sent to the ESP32 (!people, !wifi ...)
Ctrl+C stops. Opening the port does not reset the ESP32; after a reboot (cranking) or a pulled
cable recording resumes by itself. ESP32 time restarts at 0 after a reboot: "# PC" lines carry
the wall clock.
"""
import argparse
import queue
import sys
import threading
import time
from pathlib import Path

import serial
import serial.tools.list_ports

ROOT = Path(__file__).resolve().parent.parent


def find_port():
    for p in serial.tools.list_ports.comports():
        if p.vid == 0x10C4 or "CP210" in (p.description or ""):   # Silicon Labs
            return p.device
    return None


def open_port(name):
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = name, 921600, 0.2
    s.dtr = s.rts = False                     # no reset
    s.open()
    return s


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--seconds", type=float, default=0, help="stop after this long (0 = Ctrl+C)")
    ap.add_argument("--out", type=Path, default=ROOT / "car-logs")
    a = ap.parse_args()
    for st in (sys.stdout, sys.stderr):
        st.reconfigure(encoding="utf-8", errors="replace")
    a.out.mkdir(exist_ok=True)
    path = a.out / time.strftime("%Y-%m-%d_%H%M%S.log")
    typed = queue.Queue()

    def reader():
        for ln in sys.stdin:
            typed.put(ln.strip())
    threading.Thread(target=reader, daemon=True).start()

    start = shown = time.time()
    frames = last_frames = 0
    ser, buf, asked = None, b"", 0.0
    print(f"recording to {path}")
    with open(path, "w", encoding="utf-8", newline="\n") as out:
        def note(text):
            out.write(f"# PC {time.strftime('%Y-%m-%d %H:%M:%S')} {text}\n")
            out.flush()
        note("start")
        try:
            while not a.seconds or time.time() - start < a.seconds:
                try:
                    if ser is None:
                        name = a.port or find_port()
                        if not name:
                            raise serial.SerialException("no CP210x port")
                        ser, buf, asked = open_port(name), b"", 0.0
                        note(f"connected {name}")
                        print(f"connected {name}")
                    if time.time() - asked > 60:           # again now and then: harmless
                        ser.write(b"\n!log on\n")
                        asked = time.time()
                    while not typed.empty():
                        t = typed.get()
                        if t.startswith("!"):
                            ser.write(t.encode() + b"\n")
                        elif t:
                            note(f"MARK {t}")
                            print(f"MARK {t}")
                    buf += ser.read(max(1, ser.in_waiting))
                except (serial.SerialException, OSError) as e:
                    if ser is not None:
                        note("connection lost")
                        ser.close()
                        ser = None
                    print(f"no connection ({e}), retrying")
                    time.sleep(2)
                    continue
                *lines, buf = buf.split(b"\n")
                for raw in lines:
                    ln = raw.decode(errors="replace").rstrip()
                    out.write(ln + "\n")
                    if ") can0 " in ln:
                        frames += 1
                    elif ln and "# frame log on" not in ln:
                        print(ln)
                    if "CAR mode" in ln:                   # it rebooted: switch the log on again
                        note("ESP32 rebooted")
                        asked = 0.0
                if time.time() - shown > 10:
                    rate = (frames - last_frames) / (time.time() - shown)
                    print(f"-- {frames} frames, {rate:.0f}/s" + ("" if rate else "  (bus asleep?)"))
                    last_frames, shown = frames, time.time()
                    out.flush()
        except KeyboardInterrupt:
            pass
        if ser is not None:
            try:
                ser.write(b"!log off\n")
                ser.flush()
                ser.close()
            except (serial.SerialException, OSError):
                pass
        note("stop")
    print(f"{frames} frames in {path}")


if __name__ == "__main__":
    main()
