#!/usr/bin/env python3
"""Replay the synthetic scenarios into a real ESP32 (env:replay firmware) and check its output
against the same ground truth as tools/check_synthetic.py, plus a real reboot mid-drive
(LittleFS checkpoint recovery).

    python tools/check_esp32.py --port COM5                 # all scenarios + power loss, ~12 min
    python tools/check_esp32.py --port COM5 refuel --no-power-loss

Flash first: pio run -e replay -t upload. Close the serial monitor.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_synthetic as cs  # noqa: E402
import gen_log  # noqa: E402

REPLAY = Path(__file__).resolve().parent / "replay.py"
STATS = re.compile(r"# stats .*")


def replay(log, port, speed, *extra):
    cmd = [sys.executable, str(REPLAY), str(log), "--port", port, "--speed", str(speed), *extra]
    out = subprocess.run(cmd, capture_output=True, check=True).stdout.decode(errors="replace")
    return out.replace("\r", "")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("scenarios", nargs="*", help="default: all")
    ap.add_argument("--port", required=True)
    ap.add_argument("--speed", type=float, default=8)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--out", type=Path, default=gen_log.DEFAULT_OUT)
    ap.add_argument("--no-power-loss", action="store_true")
    ap.add_argument("--save", type=Path, help="keep the ESP32 output of each run in this directory")
    a = ap.parse_args()
    names = a.scenarios or list(gen_log.SCENARIOS)
    tpl = gen_log.Templates(gen_log.load_source(gen_log.DEFAULT_SRC))
    failed = checks = 0

    def save(name, out):
        if a.save:
            a.save.mkdir(parents=True, exist_ok=True)
            (a.save / f"{name}.txt").write_text(out, encoding="utf-8")

    for name in names:
        log, truth = gen_log.generate(name, a.out, tpl, seed=a.seed)
        out = replay(log, a.port, a.speed, "--wipe", "--dump")
        save(name, out)
        checks += 1
        try:
            got = cs.parse(out)
            errs = cs.check(truth, got)
        except (AttributeError, IndexError) as e:
            got, errs = None, [f"no usable ESP32 output ({e})"]
        stats = STATS.findall(out)
        if got:
            print(f"{'PASS' if not errs else 'FAIL'}  {name:13} total {got['total']:.4f} L  "
                  f"segments {len(got['segments'])}  odo {got['odo']}")
        else:
            print(f"FAIL  {name}")
        for e in errs:
            print(f"      - {e}")
        print(f"      {stats[-1] if stats else '# no stats'}")
        failed += bool(errs)

    if not a.no_power_loss:
        log, truth = gen_log.generate("highway_wrap", a.out, tpl, seed=a.seed)
        cut, back = cs.power_loss_times(truth)
        out1 = replay(log, a.port, a.speed, "--wipe", "--stop-at", str(cut))
        out2 = replay(log, a.port, a.speed, "--start-at", str(back), "--dump")   # port open = reboot
        save("power_loss_1", out1)
        save("power_loss_2", out2)
        checks += 1
        failed += not cs.eval_power_loss(truth, out2, [])
        stats = STATS.findall(out2)
        print(f"      {stats[-1] if stats else '# no stats'}")

    print(f"{checks - failed}/{checks} ESP32 checks pass")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
