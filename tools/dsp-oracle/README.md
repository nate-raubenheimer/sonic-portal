# dsp-oracle

The spike #5 Python is the reference oracle for the C++ `Analyzer`. It is test tooling, not product code. No plugin, library, or tool ships or imports it. The metric definitions and the reasons for them are in [`docs/spikes/05-telemetry-dsp.md`](../../docs/spikes/05-telemetry-dsp.md).

- `dsp.py` defines each metric.
- `run_all.py` generates the test signals, measures them, compares the results with ffmpeg `ebur128`, pyloudnorm, and analytic values, and prints a table with 73 PASS rows. The committed `results.txt` is that table.

## Run the oracle

The oracle needs Python 3.12 or later and `ffmpeg` on `PATH`.

```
python3 -m venv .venv
.venv/bin/pip install -r requirements.txt
.venv/bin/python run_all.py
```

`run_all.py` writes `results.txt` and exits 1 if any check fails. Generated WAV files go to `out/`, which git ignores. With `--check`, it compares the table with `results.txt` instead of writing it.

## Golden fixtures

`export_golden.py OUT_DIR` writes `OUT_DIR/expected.json`, with one entry per PASS row, and the float32 signals the entries name. Its docstring defines the entry format. The signals take about 350 MB, so they are regenerated from fixed seeds and never committed.

ctest runs both scripts from `core/tests/golden/tests.cmake`. `golden.oracle` runs `run_all.py --check`. `golden.export` writes the fixtures to `build/golden/`.
