"""Writes the spike #5 masking cases for core/tests/snapshot/masking_test.cpp, from the oracle's own signals.

Run with the oracle's venv: python export_masking.py ORACLE_DIR OUT_DIR

run_all.section_masking() builds the 13 C2 cases and case 1 with every track 20 dB down, and measures each with
masking_scores(). This script records those calls in order and writes OUT_DIR/masking.json, one entry per call:
  tracks     the signal files, float32 little endian with channels interleaved, as export_golden.py writes them
  fs         the sample rate
  oracle_db  the strongest C2 overlap over every pair and band, null when no band counts for any pair
  band       the band it is in, null with oracle_db
"""
import json
import os
import sys

sys.path.insert(0, sys.argv[1])
import export_golden
import run_all


def main():
    out = os.path.abspath(sys.argv[2])
    os.makedirs(out, exist_ok=True)
    calls = []
    measure = run_all.masking_scores

    def record(tracks):
        scores = measure(tracks)
        calls.append((tracks, scores["C2"]))
        return scores

    run_all.masking_scores = record
    run_all.section_masking(None)
    signals = export_golden.Signals(out)
    cases = []
    for tracks, (value, band, _) in calls:
        refs = [signals.write(x) for x in tracks]
        # The C++ test reads the float32 files, so the oracle must give the same answer on them.
        again = measure([signals.load(r) for r in refs])["C2"][0]
        if export_golden.differs(export_golden.plain(again), export_golden.plain(value)) > export_golden.SAME:
            sys.exit(f"C2 reads {value} on the signals and {again} on their float32 files")
        cases.append({"tracks": refs, "fs": run_all.FS, "oracle_db": export_golden.plain(value), "band": band})
    with open(os.path.join(out, "masking.json"), "w") as fh:
        json.dump({"generator": "core/tests/snapshot/export_masking.py", "cases": cases}, fh, indent=1)
    print(f"{len(cases)} masking cases in {out}")


if __name__ == "__main__":
    main()
