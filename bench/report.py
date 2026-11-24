#!/usr/bin/env python3
"""Summarises rt_bench runs and applies the perf rules in docs/plan/m1.md (Verification rules).

    report.py HEAD.jsonl [BASE.jsonl]

Each line of a file is one rt_bench config from one run. For each plugin and config the table gives the
median of the per-run means, their spread (largest minus smallest), and the median p99.9, in
microseconds. Checks, on the primary config (48 kHz, 64 samples) unless noted:

  allocs    any processBlock allocation, in any config and run, fails.
  ceiling   head mean or p99.9 above the plugin's absolute ceiling fails. This is the rule for a PR
            that adds audio-thread work.
  vs base   head median above base median + max(3 x base spread, 0.3 us) fails. This is the rule for a
            PR that adds no audio-thread work. Needs BASE.jsonl.

The n column shows how many runs each row has, so a run that crashed shows up as a short count.
Exits 1 if any check fails, 2 if HEAD.jsonl has no results.
"""
import json
import statistics
import sys
from collections import defaultdict

PRIMARY = (48000, 64)
CEILINGS = {"SP Track": (4.0, 40.0), "SP Master": (2.0, 30.0)}  # (mean, p99.9) in us
MIN_MARGIN = 0.3


def load(path):
    runs = defaultdict(list)
    with open(path) as fh:
        for line in fh:
            if line.strip():
                r = json.loads(line)
                runs[(r["plugin"], int(r["rate"]), r["block"])].append(r)
    return runs


def summary(rows):
    means = [r["mean_us"] for r in rows]
    return {
        "n": len(rows),
        "mean": statistics.median(means),
        "spread": max(means) - min(means),
        "p999": statistics.median(r["p999_us"] for r in rows),
        "allocs": sum(r["allocs"] for r in rows),
    }


def main(argv):
    if len(argv) not in (2, 3):
        sys.exit(__doc__)
    head = load(argv[1])
    base = load(argv[2]) if len(argv) == 3 else None
    if not head:
        print(f"no rt_bench results in {argv[1]}")
        return 2

    failed = False
    print(f"{'plugin':<10} {'config':>10} {'n':>3} {'mean':>8} {'spread':>8} {'p99.9':>8} {'allocs':>6}"
          + ("  base: n     mean   spread   p99.9" if base is not None else "") + "  checks")
    for key in sorted(head):
        plugin, rate, block = key
        h = summary(head[key])
        line = f"{plugin:<10} {f'{rate/1000:g}k/{block}':>10} {h['n']:>3} {h['mean']:>8.4f} {h['spread']:>8.4f} {h['p999']:>8.4f} {h['allocs']:>6}"
        checks = ["allocs FAIL" if h["allocs"] else "allocs ok"]
        if base is not None:
            if key in base:
                b = summary(base[key])
                line += f"  {b['n']:>7} {b['mean']:>8.4f} {b['spread']:>8.4f} {b['p999']:>7.4f}"
            else:
                b = None
                line += f"  {'(none)':>34}"
        if (rate, block) == PRIMARY:
            if plugin in CEILINGS:
                mean_cap, p999_cap = CEILINGS[plugin]
                over = h["mean"] > mean_cap or h["p999"] > p999_cap
                checks.append(f"ceiling {'FAIL' if over else 'ok'} ({mean_cap:g}/{p999_cap:g})")
                failed |= over
            if base is not None and b is not None:
                limit = b["mean"] + max(3 * b["spread"], MIN_MARGIN)
                worse = h["mean"] > limit
                checks.append(f"vs base {'FAIL' if worse else 'ok'} (limit {limit:.4f})")
                failed |= worse
        failed |= h["allocs"] > 0
        print(line + "  " + ", ".join(checks))

    sample = next(iter(head.values()))[0]
    print(f"times in us. clock tick {sample['tick_us']:.4f}, empty timed region {sample['timer_us']:.4f}.")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
