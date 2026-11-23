# telemetry-dsp (throwaway prototype)

Offline checks for spike #5. The findings are in [`docs/spikes/05-telemetry-dsp.md`](../../docs/spikes/05-telemetry-dsp.md). The real implementation will be C++ in the plugins. Do not build on this code.

- `dsp.py` has the metric definitions.
- `run_all.py` generates the test signals, measures them, compares the results with ffmpeg `ebur128`, pyloudnorm, and analytic values, and prints a pass/fail table.

```
python3.14 -m venv .venv
.venv/bin/pip install -r requirements.txt
.venv/bin/python run_all.py
```

The script needs `ffmpeg` on `PATH`. It writes `results.txt` and exits 1 if any check fails. Generated WAV files go to `out/`, which git ignores.
