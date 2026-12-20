#!/usr/bin/env python3
"""Generate the synthetic scenarios and check host_test (CarDecoder) against their ground truth.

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
        "total": float(re.search(r"fuel total: ([\d.]+) L", out).group(1)),
        "odo": int(re.findall(r"odo=(\d+)", out)[-1]),
    }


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
    return errs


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
              f"odo {got['odo']}  refuels {got['refuels']}")
        for e in errs:
            print(f"      - {e}")
        if errs and a.verbose:
            print("".join(ln + "\n" for ln in out.splitlines() if "term=" not in ln))
        failed += bool(errs)
    print(f"{len(gen_log.SCENARIOS) - failed}/{len(gen_log.SCENARIOS)} scenarios pass")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
