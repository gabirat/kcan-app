"""Replay a candump log into the ESP32 (env:replay) over USB serial.

    pip install pyserial
    python tools/replay.py logs/session1.log --port COM5 --speed 5
    python tools/replay.py logs/synthetic/refuel.log --port COM5 --speed 8 --wipe --dump

Forwards frame lines, "(t) presence MASK" and "(t) ble ADDR RSSI" lines (synthetic logs: who is
in the car / scanned phone adverts), each with a " *XXXX" CRC so the ESP32 drops lines damaged
by lost UART bytes. "# PERSON id irk name" header lines register the phones first (RAM only).
--wipe deletes the trips stored on the ESP32 first, --dump prints them (+ link stats) at the end.
--stop-at / --start-at replay only part of the log: opening the port resets the ESP32, so
"--stop-at S" followed by "--start-at S+3" is a power loss mid-drive (as host_test --stop-at).

Prints everything the ESP32 sends back. Close the PlatformIO serial monitor first
(the port can only be opened by one program).
"""
import argparse
import re
import sys
import threading
import time
import zlib

import serial

ap = argparse.ArgumentParser()
ap.add_argument("log")
ap.add_argument("--port", required=True, help="e.g. COM5 or /dev/ttyUSB0")
ap.add_argument("--baud", type=int, default=921600)
ap.add_argument("--speed", type=float, default=1.0, help="1 = real time, 5 = five times faster (max ~8)")
ap.add_argument("--loop", action="store_true", help="repeat forever")
ap.add_argument("--wipe", action="store_true", help="delete trips stored on the ESP32 before replay")
ap.add_argument("--dump", action="store_true", help="print trips stored on the ESP32 after replay")
ap.add_argument("--start-at", type=float, help="skip lines before this log time (s)")
ap.add_argument("--stop-at", type=float, help="stop at this log time (s), no dump")
a = ap.parse_args()
sys.stdout.reconfigure(errors="replace")  # bootloader garbage on non-UTF-8 consoles

rx = re.compile(rb"\((\d+\.\d+)\) (?:can0 [0-9A-Fa-f]+#[0-9A-Fa-f]*|presence ([0-9A-Fa-f]+)"
                rb"|ble [0-9A-Fa-f]{12} -?\d+)")
rx_person = re.compile(rb"^# PERSON (\d+) ([0-9a-fA-F]{32}) (.*?)\s*$")


def wire(body):
    line = body + b" *%04X\n" % (zlib.crc32(body) & 0xFFFF)
    if b" presence " in body or b" ble " in body:
        line *= 3  # presence is idempotent, ble copies are dropped as "not newer" by the ESP32
    return line


frames = []
people = []
carried = None  # last presence before --start-at: BLE would find the phones again after a reboot
with open(a.log, "rb") as f:
    for line in f:
        m = rx.search(line)
        if not m:
            pm = rx_person.match(line)
            if pm:
                people.append(b"!person %s %s %s\n" % pm.groups())
            continue
        t = float(m.group(1))
        if a.start_at is not None and t < a.start_at:
            if m.group(2):
                carried = m.group(2)
            continue
        if a.stop_at is not None and t >= a.stop_at:
            break
        if carried is not None:
            frames.append((t, wire(b"(%.6f) presence %s" % (t, carried))))
            carried = None
        frames.append((t, wire(m.group(0))))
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
if a.wipe:
    ser.write(b"!wipe\n")
    time.sleep(0.5)
for cmd in people:
    ser.write(cmd)
    time.sleep(0.05)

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
    if a.dump and a.stop_at is None:
        ser.write(b"!dump\n")
        time.sleep(2.0)
except KeyboardInterrupt:
    pass
