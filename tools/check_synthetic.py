#!/usr/bin/env python3
"""Generate the synthetic scenarios and check host_test (CarDecoder + TripTracker) against their
ground truth, then simulate a power loss mid-trip and check that the segment is recovered.

    python3 tools/check_synthetic.py                     # builds ./host_test with g++ if missing
    python3 tools/check_synthetic.py --host-test ./host_test --seed 3

Exit code 0 = all scenarios pass.
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gen_log  # noqa: E402

ROOT = gen_log.ROOT
# Decoder output is printed with 4 decimals. A run's start is detected on 0x0AA (rpm > 300),
# so it may be one 0x1D0 frame off the model's start (<= ~0.0002 L at idle).
TOL_TOTAL_L = 0.00006
TOL_RUN_L = 0.0005
# A segment split is back-dated to the presence line; the tracker knows the fuel of the last
# 0x1D0 frame (<= 100 ms earlier, <= 0.0009 L at full load). Odometer snapshots are <= 10 s old.
TOL_SEG_L = 0.001
TOL_ODO_KM = 1
CHECKPOINT_S = 10          # TripConfig::checkpointS
SEG = re.compile(r"(RECOVERED )?SEGMENT #(\d+) trip (\d+) people=0x([0-9a-f]+) tank (\d+): ([\d.]+) L, "
                 r"odo (\d+)-(\d+), (\d+) s \(([^)]+)\)")


def build_host_test(path):
    gpp = shutil.which("g++")
    if not gpp:
        sys.exit("host_test not found and no g++ on PATH (on Windows run this inside WSL)")
    src = ROOT / "tools" / "host_test.cpp"
    subprocess.run([gpp, "-std=c++17", "-O2", "-Wall", "-Wextra", f"-I{ROOT / 'include'}",
                    str(src), "-o", str(path)], check=True)


def parse(out):
    return {
        "terminals": [int(b, 16) for _, b in re.findall(r"terminal ([0-9A-F]{2}) -> ([0-9A-F]{2})", out)],
        "runs": [float(x) for x in re.findall(r"ENGINE STOPPED - this run: ([\d.]+) L", out)],
        "refuels": [(int(a), int(b)) for a, b in re.findall(r"REFUEL detected: (\d+) L -> (\d+) L", out)],
        "total": total_l(out),
        "odo": int(re.findall(r"odo=(\d+)", out)[-1]),
        "segments": parse_segments(out),
    }


def total_l(out):
    m = re.search(r"fuel total: ([\d.]+) L", out)       # host_test summary
    return float(m.group(1)) if m else float(re.findall(r"fuel=([\d.]+) L", out)[-1])  # ESP32 status


def parse_segments(out):
    return [{"recovered": bool(m[0]), "trip": int(m[2]), "people": int(m[3], 16), "tank": int(m[4]),
             "fuel_l": float(m[5]), "odo_start": int(m[6]), "odo_end": int(m[7]), "end": m[9]}
            for m in SEG.findall(out)]


def check(truth, got):
    errs = []
    if got["terminals"] != truth["terminals"]:
        errs.append(f"terminals {[hex(x) for x in got['terminals']]} != {[hex(x) for x in truth['terminals']]}")
    if abs(got["total"] - truth["fuel_total_l"]) > TOL_TOTAL_L:
        errs.append(f"fuel total {got['total']:.4f} != {truth['fuel_total_l']:.4f} L")
    exp_runs = [r["fuel_after_crank_l"] for r in truth["runs"]]
    if len(got["runs"]) != len(exp_runs):
        errs.append(f"{len(got['runs'])} runs != {len(exp_runs)}")
    for k, (g, e) in enumerate(zip(got["runs"], exp_runs)):
        if abs(g - e) > TOL_RUN_L:
            errs.append(f"run {k + 1}: {g:.4f} != {e:.4f} L")
    if got["odo"] != truth["odo_end"]:
        errs.append(f"odo {got['odo']} != {truth['odo_end']}")
    exp_ref = truth["refuels"]
    if len(got["refuels"]) != len(exp_ref):
        errs.append(f"{len(got['refuels'])} refuels != {len(exp_ref)}")
    for (a, b), e in zip(got["refuels"], exp_ref):
        if abs(a - e["from_l"]) > 1 or abs(b - e["to_l"]) > 1:
            errs.append(f"refuel {a}->{b} L != {e['from_l']}->{e['to_l']} L")
    exp_seg = truth["segments"]
    if len(got["segments"]) != len(exp_seg):
        errs.append(f"{len(got['segments'])} segments != {len(exp_seg)}")
    for k, (g, e) in enumerate(zip(got["segments"], exp_seg)):
        bad = [f for f in ("trip", "people", "tank", "end") if g[f] != e[f]]
        if abs(g["fuel_l"] - e["fuel_l"]) > TOL_SEG_L:
            bad.append("fuel")
        if abs(g["odo_start"] - e["odo_start"]) > TOL_ODO_KM or abs(g["odo_end"] - e["odo_end"]) > TOL_ODO_KM:
            bad.append("odo")
        if bad:
            errs.append(f"segment {k + 1} ({', '.join(bad)}): got {fmt_seg(g)}, expected {fmt_seg(e)}")
    return errs


def fmt_seg(s):
    return (f"trip {s['trip']} people=0x{s['people']:X} tank {s['tank']} {s['fuel_l']:.6f} L "
            f"odo {s['odo_start']}-{s['odo_end']} ({s['end']})")


def cum_l(truth, t):
    """Cumulative counted fuel at log time t (linear between the ~1 s trace samples)."""
    tr = truth["fuel_trace"]
    for (t0, c0), (t1, c1) in zip(tr, tr[1:]):
        if t0 <= t <= t1:
            return (c0 + (c1 - c0) * (t - t0) / (t1 - t0)) / 1e6
    return tr[-1][1] / 1e6


def power_loss_times(truth):
    """Power off 400 s into the first run, back 3 s later (engine still running)."""
    run = truth["runs"][0]
    cut, back = run["crank_t"] + 400, run["crank_t"] + 403
    assert cut + 60 < run["stop_t"]
    return cut, back


def check_power_loss(host_test, log, truth, store):
    store.mkdir(parents=True, exist_ok=True)
    cut, back = power_loss_times(truth)
    out1 = subprocess.run([str(host_test), str(log), "--store", str(store), "--stop-at", str(cut)],
                          capture_output=True, text=True, check=True).stdout
    out2 = subprocess.run([str(host_test), str(log), "--store", str(store), "--keep", "--start-at", str(back)],
                          capture_output=True, text=True, check=True).stdout
    errs = [] if "POWER LOSS" in out1 else ["power loss not simulated"]
    return eval_power_loss(truth, out2, errs)


def eval_power_loss(truth, out_after, errs):
    cut, back = power_loss_times(truth)
    run = truth["runs"][0]
    segs = parse_segments(out_after)
    start_l = run["cum_start_ul"] / 1e6
    lo, hi = cum_l(truth, cut - CHECKPOINT_S - 1) - start_l, cum_l(truth, cut) - start_l
    rec = [s for s in segs if s["recovered"]]
    if len(rec) != 1:
        errs.append(f"{len(rec)} recovered segments != 1")
    elif not (lo - TOL_SEG_L <= rec[0]["fuel_l"] <= hi + TOL_SEG_L) or rec[0]["trip"] != 1:
        errs.append(f"recovered {fmt_seg(rec[0])}, expected trip 1 with {lo:.4f}..{hi:.4f} L")
    after = [s for s in segs if not s["recovered"]]
    exp_after = run["cum_end_ul"] / 1e6 - cum_l(truth, back)
    if len(after) != 1 or after[0]["trip"] != 2 or abs(after[0]["fuel_l"] - exp_after) > 0.002 \
            or after[0]["people"] != truth["segments"][0]["people"]:
        errs.append(f"after reboot got {[fmt_seg(s) for s in after]}, expected trip 2 with {exp_after:.4f} L")
    if "REFUEL detected" in out_after:
        errs.append("false refuel after the reboot")
    lost = truth["runs"][0]["fuel_l"] - sum(s["fuel_l"] for s in segs)
    print(f"{'PASS' if not errs else 'FAIL'}  power loss    recovered {rec[0]['fuel_l'] if rec else 0:.4f} L, "
          f"lost {lost:.4f} L (checkpoint every {CHECKPOINT_S} s + 3 s off)")
    for e in errs:
        print(f"      - {e}")
    return not errs


def check_refuel_power_off(host_test, log, truth, store):
    """KL15 supply: power goes when the engine stops, the refuel happens unpowered. Boot (a) before
    cranking, (b) with the engine already running, (c) a reboot after that must not repeat it."""
    store.mkdir(parents=True, exist_ok=True)
    r0, r1 = truth["runs"][:2]
    rf = truth["refuels"][0]
    errs = []

    def run(*args):
        return subprocess.run([str(host_test), str(log), "--store", str(store), *map(str, args)],
                              capture_output=True, text=True, check=True).stdout
    for name, boot in (("before cranking", r1["crank_t"] - 3), ("engine running", r1["crank_t"] + 3)):
        run("--stop-at", r0["stop_t"])
        out = run("--keep", "--start-at", boot, "--stop-at", r1["crank_t"] + 45)
        got = parse(out + "fuel total: 0 L")["refuels"]
        if len(got) != 1 or abs(got[0][0] - rf["from_l"]) > 1 or abs(got[0][1] - rf["to_l"]) > 1:
            errs.append(f"boot {name}: refuels {got}, expected {rf['from_l']} -> {rf['to_l']}")
        out = run("--keep", "--start-at", r1["crank_t"] + 48)
        if "REFUEL detected" in out:
            errs.append(f"boot {name}: refuel detected again after another reboot")
        tanks = [int(m) for m in re.findall(r"SEGMENT #\d+ trip \d+ people=0x[0-9a-f]+ tank (\d+)", out)]
        if not tanks or set(tanks) != {1}:
            errs.append(f"boot {name}: segments after the refuel in tanks {tanks}, expected 1")
    print(f"{'PASS' if not errs else 'FAIL'}  refuel, power off")
    for e in errs:
        print(f"      - {e}")
    return not errs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host-test", type=Path, default=ROOT / "host_test")
    ap.add_argument("--out", type=Path, default=gen_log.DEFAULT_OUT)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--minimal", action="store_true")
    ap.add_argument("-v", "--verbose", action="store_true", help="print decoder output on failure")
    a = ap.parse_args()
    if not a.host_test.exists():
        build_host_test(a.host_test)
    tpl = gen_log.Templates(gen_log.load_source(gen_log.DEFAULT_SRC))
    failed = 0
    for name in gen_log.SCENARIOS:
        log, truth = gen_log.generate(name, a.out, tpl, seed=a.seed, minimal=a.minimal)
        out = subprocess.run([str(a.host_test.resolve()), str(log)], capture_output=True, text=True,
                             check=True).stdout
        got = parse(out)
        errs = check(truth, got)
        runs = " ".join(f"{x:.4f}" for x in got["runs"])
        print(f"{'PASS' if not errs else 'FAIL'}  {name:13} total {got['total']:.4f} L  runs [{runs}]  "
              f"odo {got['odo']}  refuels {got['refuels']}  segments {len(got['segments'])}")
        for e in errs:
            print(f"      - {e}")
        if errs and a.verbose:
            print("".join(ln + "\n" for ln in out.splitlines() if "term=" not in ln))
        failed += bool(errs)
    log, truth = gen_log.generate("highway_wrap", a.out, tpl, seed=a.seed, minimal=a.minimal)
    failed += not check_power_loss(a.host_test.resolve(), log, truth, a.out / "store")
    log, truth = gen_log.generate("refuel", a.out, tpl, seed=a.seed, minimal=a.minimal)
    failed += not check_refuel_power_off(a.host_test.resolve(), log, truth, a.out / "store")
    total = len(gen_log.SCENARIOS) + 2
    print(f"{total - failed}/{total} checks pass")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
