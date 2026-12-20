"""Replay a candump log into the ESP32 (env:replay) over USB serial.

    pip install pyserial
    python tools/replay.py logs/session1.log --port COM5 --speed 5

Prints everything the ESP32 sends back. Close the PlatformIO serial monitor first
(the port can only be opened by one program).
"""
import argparse
import re
import sys
import threading
import time

import serial

ap = argparse.ArgumentParser()
ap.add_argument("log")
ap.add_argument("--port", required=True, help="e.g. COM5 or /dev/ttyUSB0")
ap.add_argument("--baud", type=int, default=921600)
ap.add_argument("--speed", type=float, default=1.0, help="1 = real time, 5 = five times faster (max ~8)")
ap.add_argument("--loop", action="store_true", help="repeat forever")
a = ap.parse_args()

rx = re.compile(rb"\((\d+\.\d+)\) can0 [0-9A-Fa-f]+#[0-9A-Fa-f]*")
frames = []
with open(a.log, "rb") as f:
    for line in f:
        m = rx.search(line)
        if m:
            frames.append((float(m.group(1)), m.group(0) + b"\n"))
if not frames:
    sys.exit("no frames found in log")
print(f"{len(frames)} frames, {frames[-1][0] - frames[0][0]:.0f} s of log, speed x{a.speed}")

ser = serial.Serial(a.port, a.baud, timeout=0.1)
time.sleep(2.0)  # opening the port resets the ESP32; wait for it to boot


def reader():
    while True:
        line = ser.readline()
        if line:
            sys.stdout.write(line.decode(errors="replace"))
            sys.stdout.flush()


threading.Thread(target=reader, daemon=True).start()

try:
    while True:
        t0 = frames[0][0]
        start = time.monotonic()
        for t, line in frames:
            wait = (t - t0) / a.speed - (time.monotonic() - start)
            if wait > 0:
                time.sleep(wait)
            ser.write(line)
        if not a.loop:
            break
    time.sleep(1.0)
except KeyboardInterrupt:
    pass
