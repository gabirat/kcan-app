#!/usr/bin/env python3
"""Synthetic K-CAN log generator (BMW E87 116i) for host-test / replay fixtures.

Builds candump logs for situations the real parked log lacks (driving, several engine
starts, a refuel, high-load counter wrap) from REAL frames:

  * Background traffic (all IDs the decoder does not use) is looped from windows of the real
    log that match the simulated car state (off / key / ignition / cranking / running).
  * The decoded IDs - 0x0AA RPM, 0x130 terminal, 0x1D0 coolant + fuel counter, 0x330
    odometer / tank / range - are re-emitted on their real schedule with real payloads of
    the same state, only the decoded bytes are overwritten from a simple car model.

Scenarios also contain "(t) presence MASK" lines (who is in the car - stand-in for the BLE
layer, bit i = registered person i).

Every log gets a sidecar <name>.expected.json with the ground truth (fuel counted by the
"DME", odometer, refuels, terminal sequence, trip segments per set of people) that
tools/check_synthetic.py compares with host_test output.

LIMITS - the logs are synthetic: undecoded IDs (e.g. 0x1A6 speed candidate, 0x349 fuel
senders) still show a parked car. Behaviour that was not observed on the car (KOMBI tank
update after a refuel, restart before the counter reset, counter units) is modelled
from assumptions noted below. Never use these logs to verify NEW decoding.

    python tools/gen_log.py --list
    python tools/gen_log.py --all                     # -> logs/synthetic/*.log + *.expected.json
    python tools/gen_log.py refuel --seed 2 --minimal # only the decoded IDs
"""
import argparse
import json
import math
import random
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_SRC = ROOT / "logs" / "2026-12-20_parked_coldstart_revs.log"
DEFAULT_OUT = ROOT / "logs" / "synthetic"

LINE = re.compile(r"\((\d+\.\d+)\) can0 ([0-9A-Fa-f]+)#([0-9A-Fa-f]*)")

ID_RPM, ID_TERM, ID_ENGINE, ID_KOMBI = 0x0AA, 0x130, 0x1D0, 0x330
DECODED = (ID_RPM, ID_TERM, ID_ENGINE, ID_KOMBI)
# (period s, offset s) of the decoded IDs - matches the real log closely enough
SCHEDULE = {ID_RPM: (0.1, 0.000), ID_ENGINE: (0.1, 0.040), ID_TERM: (0.1, 0.070),
            ID_KOMBI: (10.0, 0.287)}

# Windows of the real log per car state (log time, s) - timeline in logs/README.md.
# Allowed 0x130 byte-0 values are checked when loading, so a wrong window fails loudly.
WINDOWS = {
    "off":   ((520.0, 630.0), {0x00}),        # terminal 00, bus awake, after the run
    "key":   ((43.3, 46.7), {0x41}),          # KL R (also used for 0x40)
    "ign":   ((47.2, 63.8), {0x45}),          # ignition on, engine not running
    "crank": ((63.95, 65.05), {0x55, 0x45}),
    "run":   ((360.0, 500.0), {0x45}),        # warm idle
}

# ---- car model constants (assumptions, see docs/decisions.md) ----
COUNTER_RESET_S = 6.2      # 0x1D0 counter -> 0 and RPM -> 0xFFFF after engine off (real: ~6.2 s)
RPM_STOP_DECAY_S = 0.9     # real: 502.7 key off -> 503.8 rpm 0
IDLE_WARM_RPM = 805
IDLE_UL_S = 225.0          # warm idle fuel, real log 400-480 s: 22.5 counts / 100 ms
CRANK_UL_S = 1500.0        # real: ~1000 counts during the ~0.5 s before rpm > 300
MAX_UL_S = 9000.0          # ~85 kW full load
UL_PER_KWH_S = 97.0        # 260 g/kWh, 0.745 g/ml -> ul/s per kW at the wheels
MASS, CDA, CRR, RHO = 1300.0, 0.66, 0.012, 1.2
GEAR_RPM_PER_KMH = [125, 70, 47, 36, 28]   # 5-speed, ~2800 rpm @ 100 km/h in 5th
GEAR_UP_KMH = [15, 30, 50, 70]
CUTOFF_RPM = 1300          # overrun fuel cut-off above this rpm
RANGE_L_PER_100 = 8.2      # KOMBI range: real 48.5 L -> 591 km

# ---- trip / segment rules - must match TripConfig in include/trips.h ----
DEBOUNCE_S = 30            # presence change must hold this long to split a segment
GRACE_S = 90               # changes within this time after the trip start relabel segment 1
MARGIN_S = 5               # scenarios keep this far from the thresholds above (no ambiguity)


def load_source(path):
    frames = []
    with open(path, "r", errors="replace") as f:
        for line in f:
            m = LINE.search(line)
            if m:
                frames.append((float(m.group(1)), int(m.group(2), 16), bytes.fromhex(m.group(3))))
    if not frames:
        sys.exit(f"no frames in {path}")
    return frames


class Templates:
    """Per car state: looped background frames + real payloads of the decoded IDs."""

    def __init__(self, frames):
        self.bg, self.period, self.payloads = {}, {}, {}
        for state, ((a, b), terms) in WINDOWS.items():
            win = [(t - a, i, d) for t, i, d in frames if a <= t < b]
            bad = {d[0] for _, i, d in win if i == ID_TERM and d and d[0] not in terms}
            if bad:
                sys.exit(f"template '{state}' {a}-{b} s has terminal {sorted(bad)} - wrong window?")
            self.bg[state] = [(t, i, d) for t, i, d in win if i not in DECODED]
            self.period[state] = b - a
            self.payloads[state] = {i: [d for _, j, d in win if j == i] for i in DECODED}
        for state in WINDOWS:                       # fill gaps (e.g. no 0x330 in a short window)
            for i in DECODED:
                if not self.payloads[state][i]:
                    self.payloads[state][i] = next(self.payloads[s][i] for s in WINDOWS if self.payloads[s][i])
        self.reset()

    def reset(self):
        """Rewind the loops, so each scenario's output depends only on its own seed."""
        self.pos = {s: 0.0 for s in WINDOWS}         # loop position per state
        self.pidx = {}

    def background(self, state, t0, dur):
        """Background frames for [t0, t0+dur), continuing the loop where it stopped last time."""
        out, period, start = [], self.period[state], self.pos[state]
        end = start + dur
        k = int(start // period)
        while k * period < end:
            base = k * period
            for rt, i, d in self.bg[state]:
                tt = base + rt
                if tt < start:
                    continue
                if tt >= end:
                    break
                out.append((t0 + tt - start, i, d))
            k += 1
        self.pos[state] = end
        return out

    def payload(self, state, can_id):
        lst = self.payloads[state][can_id]
        n = self.pidx.get((state, can_id), 0)
        self.pidx[(state, can_id)] = n + 1
        return bytearray(lst[n % len(lst)])


class Sim:
    """Car model + frame writer. Scenario functions call the step methods in order."""

    def __init__(self, tpl, seed, *, ambient=6.0, coolant=None, odo_km=238109.4, tank_l=48.6,
                 minimal=False, t0=30.0):
        self.tpl, self.rng, self.minimal = tpl, random.Random(seed), minimal
        self.t = t0
        self.ambient = ambient
        self.coolant = ambient if coolant is None else coolant
        self.odo = odo_km
        self.tank = tank_l
        self.terminal = 0x00
        self.running = False
        self.cranking = False
        self.rpm = 0.0
        self.v = 0.0                    # km/h
        self.acc_ul = 0.0               # fuel counted this run (float, ul)
        self.counter = 0                # 0x1D0 value, int(acc_ul) mod 65536 / 0 after reset
        self.counter_live = False
        self.stop_t = None              # time of last engine off (key to 0x41)
        self.stop_rpm = 0.0
        self.noise = 1.0
        self.lines = []
        self.truth = {"runs": [], "refuels": [], "terminals": [0x00], "events": []}
        self.odo_start = int(self.odo)
        self.total_counted = 0
        self._run_rec = None
        self.in_run = False             # from cranking until engine off
        self.queue = []                 # scheduled presence changes (t, mask)
        self.pevents = []               # emitted presence changes with model state
        self.fuel_trace = []            # [t, cumulative fuel ul] about once a second

    def cum_ul(self):
        return self.total_counted + (int(self.acc_ul) if self.in_run else 0)

    # ---------------- model ----------------
    def idle_rpm(self):
        return IDLE_WARM_RPM + max(0.0, 60.0 - self.coolant) * 6.0   # 6 C -> ~1130 rpm (real ~1090)

    def gear_rpm(self, v):
        if v <= 0.5:
            return self.idle_rpm()
        g = sum(v > x for x in GEAR_UP_KMH)
        return max(self.idle_rpm(), max(v, 8.0) * GEAR_RPM_PER_KMH[g])

    def fuel_rate(self, a_mps2):
        """ul/s at the current state."""
        if self.cranking:
            return CRANK_UL_S
        if not self.running:
            return 0.0
        vm = self.v / 3.6
        p_kw = (0.5 * RHO * CDA * vm ** 3 + CRR * MASS * 9.81 * vm + MASS * a_mps2 * vm) / 1000.0
        if p_kw < 0 and self.rpm > CUTOFF_RPM:
            return 0.0                                          # overrun cut-off
        idle = IDLE_UL_S * (self.rpm / IDLE_WARM_RPM) ** 1.1    # 3400 rpm no load -> ~1100 (real ~1100)
        return min(MAX_UL_S, idle + max(0.0, p_kw) * UL_PER_KWH_S) * self.noise

    def advance(self, t, v_of_t, a_mps2):
        while self.t < t - 1e-9:
            dt = min(0.01, t - self.t)
            self.t += dt
            self.v = v_of_t(self.t)
            if self.running:
                self.rpm = self.gear_rpm(self.v)
            elif self.stop_t is not None and not self.cranking:
                self.rpm = self.stop_rpm * max(0.0, 1.0 - (self.t - self.stop_t) / RPM_STOP_DECAY_S)
            rate = self.fuel_rate(a_mps2)
            self.acc_ul += rate * dt
            self.tank -= rate * dt / 1e6
            self.odo += self.v * dt / 3600.0
            if self.running and self.coolant < 90.0:
                self.coolant = min(90.0, self.coolant + (0.08 + rate * 0.00012) * dt)
            elif not self.running:
                self.coolant -= (self.coolant - self.ambient) * dt / 1800.0
            if self.counter_live:
                self.counter = int(self.acc_ul) & 0xFFFF
            if self.stop_t is not None and self.counter_live and self.t - self.stop_t >= COUNTER_RESET_S:
                self.counter_live = False
                self.counter = 0

    def rpm_raw(self):
        if self.running or self.cranking:
            return min(0xFFFE, int(self.rpm * 4))
        if self.terminal == 0x45:
            return 0
        if self.stop_t is not None and self.t - self.stop_t < COUNTER_RESET_S:
            return int(self.rpm * 4)
        return 0xFFFF

    def state(self):
        if self.cranking:
            return "crank"
        if self.running:
            return "run"
        return {0x00: "off", 0x40: "key", 0x41: "key", 0x45: "ign"}.get(self.terminal, "ign")

    # ---------------- frame emission ----------------
    def decoded_frame(self, can_id, t):
        d = self.tpl.payload(self.state(), can_id)
        if can_id == ID_RPM:
            r = self.rpm_raw()
            d[4], d[5] = r & 0xFF, r >> 8
        elif can_id == ID_TERM:
            d[0] = self.terminal
        elif can_id == ID_ENGINE:
            d[0] = max(0, min(255, int(round(self.coolant)) + 48))
            d[4], d[5] = self.counter & 0xFF, self.counter >> 8
            self.noise = max(0.7, 1.0 + self.rng.gauss(0, 0.08))   # per-100 ms injection jitter
        elif can_id == ID_KOMBI:
            odo = int(self.odo)
            d[0], d[1], d[2] = odo & 0xFF, (odo >> 8) & 0xFF, (odo >> 16) & 0xFF
            tank = max(0, int(self.tank + 0.5))
            d[3] = tank
            rng_km = min(0xFFF, int(max(0.0, self.tank) / RANGE_L_PER_100 * 100))
            raw = (rng_km << 4) | (d[6] & 0x0F)
            d[6], d[7] = raw & 0xFF, raw >> 8
        return bytes(d)

    def segment(self, dur, v0=None, v1=None):
        """Simulate dur seconds in the current state; speed linear v0 -> v1 (km/h)."""
        if dur <= 0:
            return
        t0 = self.t
        v0 = self.v if v0 is None else v0
        v1 = v0 if v1 is None else v1
        a = (v1 - v0) / 3.6 / dur
        v_of_t = lambda t: v0 + (v1 - v0) * min(1.0, (t - t0) / dur)
        ev = [] if self.minimal else [(t, 1, i, d) for t, i, d in self.tpl.background(self.state(), t0, dur)]
        for can_id, (per, off) in SCHEDULE.items():
            n = math.ceil((t0 - off) / per - 1e-9)
            while n * per + off < t0 + dur - 1e-9:
                ev.append((n * per + off, 0, can_id, None))
                n += 1
        while self.queue and self.queue[0][0] < t0 + dur:
            pt, mask = self.queue.pop(0)
            ev.append((max(pt, t0), 2, mask, None))
        ev.sort(key=lambda e: e[0])
        for t, kind, can_id, data in ev:
            self.advance(t, v_of_t, a)
            if kind == 2:
                self.lines.append(f"({t:.6f}) presence {can_id:X}")
                self.pevents.append({"t": t, "mask": can_id, "cum_ul": self.cum_ul(), "odo": int(self.odo)})
                continue
            if kind == 0:
                data = self.decoded_frame(can_id, t)
                if can_id == ID_RPM and (not self.fuel_trace or t - self.fuel_trace[-1][0] >= 1.0):
                    self.fuel_trace.append([round(t, 2), self.cum_ul()])
            self.lines.append(f"({t:.6f}) can0 {can_id:03X}#{data.hex().upper()}")
        self.advance(t0 + dur, v_of_t, a)

    def mark(self, text):
        self.lines.append(f"# SYN t={self.t:.1f} {text}")
        self.truth["events"].append([round(self.t, 1), text])

    def set_terminal(self, v):
        if v != self.terminal:
            self.terminal = v
            self.truth["terminals"].append(v)

    # ---------------- scenario steps ----------------
    def presence_in(self, dt, mask):
        """Schedule a presence change dt seconds from now (emitted during later steps)."""
        self.queue.append((self.t + dt, mask))
        self.queue.sort()

    def off(self, dur):
        self.set_terminal(0x00)
        self.segment(dur)

    def sleep(self, dur, refuel_l=0.0):
        """Car locked, bus asleep: no frames. A refuel happens here (KOMBI shows it on wake-up
        - assumption, not yet observed on the car)."""
        assert not self.running and self.terminal == 0x00
        assert not self.queue or self.queue[0][0] >= self.t + dur, "no presence changes while asleep"
        self.mark(f"bus asleep {dur:.0f} s")
        for _ in range(int(dur * 10)):
            self.t += 0.1
            self.coolant -= (self.coolant - self.ambient) * 0.1 / 1800.0
        if refuel_l:
            before = max(0, int(self.tank + 0.5))
            self.tank += refuel_l
            self.truth["refuels"].append({"t": round(self.t, 1), "from_l": before,
                                          "to_l": int(self.tank + 0.5), "pumped_l": refuel_l})
            self.mark(f"refuel +{refuel_l:.1f} L while asleep")
        self.mark("bus wakes up (unlock)")

    def ignition(self):
        steps = {0x00: [(0x40, 1.5), (0x41, 2.0), (0x45, 3.0)],
                 0x40: [(0x41, 2.0), (0x45, 3.0)],
                 0x41: [(0x45, 3.0)], 0x45: []}[self.terminal]
        for term, dur in steps:
            self.set_terminal(term)
            self.segment(dur)

    def start(self, crank_s=1.2):
        if self.stop_t is not None:
            assert self.t - self.stop_t > COUNTER_RESET_S + 0.5, "restart before counter reset is not modelled"
        self.ignition()
        self.mark("cranking")
        self.set_terminal(0x55)
        self.cranking, self.stop_t = True, None
        self.acc_ul, self.counter, self.counter_live = 0.0, 0, True
        self.in_run = True
        self._run_rec = {"crank_t": round(self.t, 3), "cum_start_ul": self.total_counted,
                         "odo_start": int(self.odo)}
        n = int(crank_s / 0.1)
        for k in range(n):                                  # cranking rpm ~100-250
            self.rpm = 100 + 150 * k / n
            self.segment(0.1, 0, 0)
        self._run_rec["crank_ul"] = int(self.acc_ul)
        self.cranking, self.running = False, True
        self.rpm = self.idle_rpm()
        self.set_terminal(0x45)
        self.mark("engine running")

    def idle(self, dur):
        assert self.running
        self.segment(dur, 0, 0)

    def drive(self, legs):
        """legs: (target km/h, hold s[, accel m/s2]). Decel uses 2 m/s2."""
        assert self.running
        for leg in legs:
            target, hold = leg[0], leg[1]
            acc = leg[2] if len(leg) > 2 else 1.2
            dv = target - self.v
            if abs(dv) > 0.01:
                rate = acc if dv > 0 else 2.0
                self.segment(abs(dv) / 3.6 / rate, self.v, target)
            self.segment(hold, target, target)

    def stop(self, dur=8.0):
        """Key back to KL R: injection stops, rpm decays, counter frozen then reset."""
        assert self.running and self.v < 0.5
        self.mark("engine off")
        self.running = False
        self.stop_t, self.stop_rpm = self.t, self.rpm
        self.set_terminal(0x41)
        counted = int(self.acc_ul)
        self.total_counted += counted
        self.in_run = False
        rec = self._run_rec
        rec.update(stop_t=round(self.t, 3), fuel_l=counted / 1e6,
                   fuel_after_crank_l=(counted - rec["crank_ul"]) / 1e6,
                   cum_end_ul=self.total_counted, odo_end=int(self.odo))
        self.truth["runs"].append(rec)
        self.segment(max(dur, COUNTER_RESET_S + 0.5))

    def key_out(self, wait_s=4.0):
        self.set_terminal(0x41)
        self.segment(wait_s)
        self.set_terminal(0x40)
        self.segment(1.3)
        self.set_terminal(0x00)

    def expected_segments(self):
        """Ground truth segments from the trip/segment rules (see include/trips.h)."""
        ev, runs = self.pevents, self.truth["runs"]
        eff = []
        for k, e in enumerate(ev):                  # effective = stable for DEBOUNCE_S
            gap = ev[k + 1]["t"] - e["t"] if k + 1 < len(ev) else 1e9
            assert abs(gap - DEBOUNCE_S) > MARGIN_S, f"presence at {e['t']:.1f}: too close to debounce"
            if gap >= DEBOUNCE_S:
                eff.append(e)
        segs, mask, k = [], 0, 0
        for n, r in enumerate(runs):
            while k < len(eff) and eff[k]["t"] < r["crank_t"]:
                mask = eff[k]["mask"]
                k += 1
            tank = sum(1 for rf in self.truth["refuels"] if rf["t"] < r["crank_t"])
            seg = {"trip": n + 1, "people": mask, "tank": tank, "start_ul": r["cum_start_ul"],
                   "odo_start": r["odo_start"]}
            while k < len(eff) and eff[k]["t"] < r["stop_t"]:
                e = eff[k]
                k += 1
                assert e["t"] + DEBOUNCE_S + MARGIN_S < r["stop_t"], f"presence at {e['t']:.1f}: too close to stop"
                assert abs(e["t"] - r["crank_t"] - GRACE_S) > MARGIN_S, f"presence at {e['t']:.1f}: too close to grace"
                if e["mask"] == mask:
                    continue
                mask = e["mask"]
                if e["t"] < r["crank_t"] + GRACE_S:
                    seg["people"] = mask
                else:
                    segs.append(dict(seg, end_ul=e["cum_ul"], odo_end=e["odo"], end="presence"))
                    seg = {"trip": n + 1, "people": mask, "tank": tank, "start_ul": e["cum_ul"],
                           "odo_start": e["odo"]}
            segs.append(dict(seg, end_ul=r["cum_end_ul"], odo_end=r["odo_end"], end="trip end"))
        for s in segs:
            s["fuel_l"] = (s.pop("end_ul") - s.pop("start_ul")) / 1e6
        return segs

    def result(self, name, seed, src):
        assert not self.queue, "presence changes scheduled after the end of the scenario"
        self.truth.update(
            segments=self.expected_segments(),
            presence=[[round(e["t"], 3), e["mask"]] for e in self.pevents],
            fuel_trace=self.fuel_trace,
            scenario=name, seed=seed, source=src.name, synthetic=True,
            fuel_total_l=self.total_counted / 1e6, odo_start=self.odo_start, odo_end=int(self.odo),
            tank_end_l=max(0, int(self.tank + 0.5)),
            frames=sum(1 for ln in self.lines if ln.startswith("(")))
        return self.truth


# ---------------- scenarios ----------------
CITY = [(30, 10), (50, 35), (0, 20), (50, 50), (30, 15), (0, 25), (60, 60), (50, 40), (0, 30),
        (40, 30), (0, 10)]


def sc_drive_city(s):
    """Cold start, ~13 min of city driving; person 0 found before the start, person 1 late
    (grace), a 12 s BLE dropout (no split), person 1 leaves, person 2 joins."""
    s.presence_in(2, 0x1)
    s.off(10)
    s.start()
    s.presence_in(25, 0x3)          # 2nd phone found 26 s after cranking -> whole start is 0x3
    s.presence_in(250, 0x1)         # BLE dropout of person 1 ...
    s.presence_in(262, 0x3)         # ... back after 12 s -> no split
    s.presence_in(400, 0x1)         # person 1 gets out
    s.presence_in(600, 0x5)         # person 2 gets in
    s.idle(30)
    s.drive(CITY + CITY)
    s.idle(10)
    s.stop()
    s.key_out()
    s.off(30)


def sc_multi_start(s):
    """Three runs: short trip with nobody detected, long park (bus asleep), trip where person 0
    joins person 1 midway, restart from KL R where person 2 replaces person 0."""
    s.off(10)
    s.start()
    s.idle(20)
    s.drive(CITY[:6])
    s.stop()
    s.key_out()
    s.off(15)
    s.sleep(900)
    s.presence_in(1, 0x2)
    s.off(5)
    s.start()
    s.presence_in(150, 0x3)
    s.idle(15)
    s.drive(CITY[6:] + CITY[:3])
    s.stop(dur=20)                  # stay in KL R, then start again
    s.start()
    s.presence_in(40, 0x6)
    s.idle(10)
    s.drive(CITY[3:8] + [(0, 5)])
    s.stop()
    s.key_out()
    s.off(30)


def sc_refuel(s):
    """Low tank, drive, park, refuel +31 L while the bus sleeps, drive on (person 0 only)."""
    s.presence_in(1, 0x1)
    s.off(10)
    s.start()
    s.idle(20)
    s.drive(CITY[:8] + [(0, 5)])
    s.stop()
    s.key_out()
    s.off(10)
    s.sleep(300, refuel_l=31.0)
    s.off(8)
    s.start()
    s.idle(20)
    s.drive(CITY[:6])
    s.stop()
    s.key_out()
    s.off(30)


def sc_highway_wrap(s):
    """Warm engine, motorway at 130-140 km/h with full-throttle bursts: the 0x1D0 counter
    wraps every ~8-25 s. Three people the whole way."""
    s.presence_in(1, 0x7)
    s.off(8)
    s.start()
    s.idle(10)
    s.drive([(50, 40), (0, 10), (60, 20), (100, 5, 2.5), (130, 240, 1.5), (100, 20), (140, 60, 2.2),
             (130, 300), (80, 20), (130, 120, 2.5), (60, 30), (0, 10)])
    s.stop()
    s.key_out()
    s.off(30)


SCENARIOS = {
    "drive_city":   (sc_drive_city,   dict(ambient=4.0)),
    "multi_start":  (sc_multi_start,  dict(ambient=8.0, tank_l=36.2)),
    "refuel":       (sc_refuel,       dict(ambient=10.0, coolant=40.0, tank_l=12.3)),
    "highway_wrap": (sc_highway_wrap, dict(ambient=12.0, coolant=88.0, tank_l=40.4)),
}


def generate(name, out_dir, tpl, src=DEFAULT_SRC, seed=1, minimal=False):
    fn, kw = SCENARIOS[name]
    tpl.reset()
    sim = Sim(tpl, seed, minimal=minimal, **kw)
    fn(sim)
    truth = sim.result(name, seed, Path(src))
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    log = out_dir / f"{name}.log"
    header = [f"# SYNTHETIC K-CAN log - tools/gen_log.py scenario={name} seed={seed}"
              f"{' minimal' if minimal else ''} source={Path(src).name}",
              f"# {(fn.__doc__ or '').strip().splitlines()[0]}",
              "# Decoded IDs 0AA 130 1D0 330 come from a model; all other IDs show a parked car."]
    log.write_text("\n".join(header + sim.lines) + "\n", newline="\n")
    (out_dir / f"{name}.expected.json").write_text(json.dumps(truth, indent=1) + "\n", newline="\n")
    return log, truth


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("scenarios", nargs="*", help="scenario names (see --list)")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--src", type=Path, default=DEFAULT_SRC, help="real log used as template")
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--minimal", action="store_true", help="emit only the decoded IDs")
    a = ap.parse_args()
    if a.list:
        for n, (fn, _) in SCENARIOS.items():
            print(f"{n:14} {fn.__doc__.strip()}")
        return
    names = list(SCENARIOS) if a.all else a.scenarios
    if not names:
        ap.error("give scenario names, --all or --list")
    unknown = [n for n in names if n not in SCENARIOS]
    if unknown:
        ap.error(f"unknown scenario(s): {', '.join(unknown)}")
    tpl = Templates(load_source(a.src))
    for n in names:
        log, t = generate(n, a.out, tpl, a.src, a.seed, a.minimal)
        runs = ", ".join(f"{r['fuel_l']:.4f}" for r in t["runs"])
        print(f"{log}: {t['frames']} frames, runs [{runs}] L, total {t['fuel_total_l']:.4f} L, "
              f"odo {t['odo_start']}->{t['odo_end']}, refuels {len(t['refuels'])}")
        for g in t["segments"]:
            print(f"    trip {g['trip']} people=0x{g['people']:X} tank {g['tank']}: {g['fuel_l']:.6f} L, "
                  f"odo {g['odo_start']}-{g['odo_end']} ({g['end']})")


if __name__ == "__main__":
    main()
