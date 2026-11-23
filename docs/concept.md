# Cross-DAW MCP Audio Plugin Suite — Concept & Architecture

## 1. Concept & Feasibility Overview

**Core Idea:** A cross-platform, cross-DAW audio plugin suite (VST3/AU/CLAP) that acts as a Model Context Protocol (MCP) server for an AI mixing agent.
* **Master Plugin (Orchestrator / MCP Server):** Placed on the master bus. Exposes tools to the AI model, aggregates mix-wide telemetry, and dispatches commands to track plugins.
* **Track & Group Plugins (Subagents / Channel Strips / VST Hosts):** Placed on individual tracks and groups. Automatically network with the master plugin, run local DSP analysis, provide built-in mixing tools (EQ, level, panning, compression), and optionally host 3rd-party VST3/AU plugins.

**Feasibility:** Technically feasible using standard audio frameworks like **JUCE**.

### What Is Straightforward
* **Inter-Plugin Networking:** Solved via local sockets, pipes, or shared memory so track plugins auto-register with the master plugin.
* **Master Plugin as MCP Server:** Can spin up a lightweight local HTTP/SSE MCP server on a background thread.
* **Track Plugins as VST Hosts:** JUCE’s `AudioPluginFormatManager` allows hosting 3rd-party VST3/AU plugins alongside custom built-in DSP.

### Key Engineering Bottlenecks
* **Real-Time "Hearing":** Multimodal AI models that accept audio streams are optimized for speech, not subtle mixing acoustics (e.g., a 2 dB buildup at 250 Hz). Structured DSP telemetry is far more reliable than raw audio.
* **Dynamic VST Loading & PDC:** Loading 3rd-party VSTs dynamically allocates memory and alters plugin latency. Instantiation must happen off the audio thread, and DAWs can handle live Plugin Delay Compensation (PDC) updates clumsily during playback.
* **3rd-Party Parameter Bloat:** Exposing all parameters of arbitrary 3rd-party plugins floods the LLM context window with cryptically named controls. **Recommendation:** Start with built-in DSP tools for Phase 1 and treat 3rd-party VST hosting as Phase 2.

---

## 2. Market Landscape (Cross-Platform, Cross-DAW MCP)

While adjacent audio MCP projects exist, nothing currently fills this exact niche:
* **DAW-Specific MCP Servers:** Most existing tools (e.g., *AbletonMCP*, *TwelveTake REAPER MCP*) rely on a single DAW’s proprietary scripting API. TwelveTake pairs its REAPER bridge with a custom JSFX analyzer plugin for loudness/spectral telemetry, but remains locked to REAPER.
* **Generic VST/AU MCP Wrappers:** Early open-source projects (e.g., *mcp-vst-sidechain*) wrap single plugins to expose parameters to an AI agent rather than providing a networked, multi-track mixing ecosystem.
* **The Market Gap:** Because DAW scripting APIs vary wildly (and some, like Logic Pro or Pro Tools, are heavily restricted), building the entire MCP orchestrator, telemetry analyzer, and channel strip/VST host inside a self-contained **VST3/AU/CLAP plugin suite** sidesteps DAW bridges entirely and delivers a consistent AI mixing workflow across any host.

---

## 3. Letting the AI "See" Audio (DSP Telemetry Strategy)

Instead of streaming raw audio to the AI, the plugins aggregate audio over a short playback window (e.g., 2–4 bars) into a lightweight JSON dashboard:

* **Musical Frequency Bands:** Summarize FFT data into 7–10 standard mixing bands (Sub, Bass, Low-Mid, Mid, Upper-Mid, Presence, Air) in dBFS rather than sending raw 2048-bin arrays.
* **Dynamics & Loudness:** Short-Term LUFS, True Peak, and **Crest Factor** (peak-to-RMS ratio) to convey punchiness vs. over-compression.
* **Stereo & Phase:** Stereo width, L/R balance, and phase correlation (-1.0 to +1.0) to detect mono-compatibility issues.
* **Track Metadata:** Track name, group/role (e.g., `Drums > Snare`), and current active FX settings.
* **Masking Matrix:** The master plugin cross-references track spectra to flag frequency collisions directly (e.g., Lead Vocal and Rhythm Guitar both peaking in the 2–4 kHz range).

---

## 4. Closed-Loop "Listen, Adjust, Verify" Workflow

Treating time-averaged band snapshots as a state machine allows the AI to iterate safely without chasing transients or over-processing the mix.

1. **Capture a Baseline Snapshot:** Loop a 2–4 bar representative section (e.g., chorus). The master plugin averages the 7–10 frequency bands across all tracks and the master bus.
2. **Diagnose & Plan Bounded Moves:** The AI inspects the telemetry and masking alerts, choosing 1–2 targeted adjustments rather than tweaking every track simultaneously.
3. **Save State & Apply via MCP:** The master plugin saves an internal undo checkpoint, then dispatches clamped EQ, level, or dynamics commands to the target track plugins.
4. **Wait for DSP Averages to Settle:** Pause for 1–2 bars of playback while track plugins flush old buffers and compute fresh averages.
5. **Verify Deltas & Commit or Roll Back:** Compare the new snapshot against the baseline. If the target improved without collateral issues (e.g., True Peak clipping, phase drop, or new masking), commit the move; otherwise, trigger an automatic rollback.

### Built-In Guardrails (Enforced in Plugin Code)
* **Step-Size Clamping:** Cap single-pass EQ moves to ±3 dB and cumulative EQ per band to ±6 dB.
* **Deadband (Hysteresis):** Ignore band deviations smaller than 1.5 dB so the AI stops iterating once the mix is balanced.
* **Iteration Cap:** Hard-limit each mixing request to 3–5 loops before pausing for human approval.
* **Auto-Gain Compensation:** Match track LUFS after EQ moves so the AI evaluates tonal balance rather than mistaking louder audio for better audio.

---

## 5. MCP Interface & Telemetry Schema

### Telemetry Payload (`get_mix_telemetry` Response)

```json
{
  "snapshot_id": "snap_042",
  "window_bars": 4,
  "master": {
    "short_term_lufs": -13.8,
    "true_peak_db": -1.2,
    "phase_correlation": 0.78,
    "bands_db": {
      "sub_20_60": -18.4,
      "bass_60_250": -12.1,
      "low_mid_250_500": -10.5,
      "mid_500_2k": -14.2,
      "upper_mid_2k_4k": -13.9,
      "presence_4k_8k": -16.8,
      "air_8k_20k": -22.5
    }
  },
  "tracks": [
    {
      "track_id": "trk_01",
      "name": "Lead Vocal",
      "group": "Vocals",
      "lufs": -16.2,
      "crest_factor_db": 9.4,
      "bands_db": {
        "sub_20_60": -60.0,
        "bass_60_250": -28.0,
        "low_mid_250_500": -19.5,
        "mid_500_2k": -14.0,
        "upper_mid_2k_4k": -11.2,
        "presence_4k_8k": -15.4,
        "air_8k_20k": -21.0
      }
    },
    {
      "track_id": "trk_02",
      "name": "Rhythm Guitar",
      "group": "Guitars",
      "lufs": -17.5,
      "crest_factor_db": 6.1,
      "bands_db": {
        "sub_20_60": -55.0,
        "bass_60_250": -19.0,
        "low_mid_250_500": -14.2,
        "mid_500_2k": -15.1,
        "upper_mid_2k_4k": -11.8,
        "presence_4k_8k": -24.0,
        "air_8k_20k": -38.0
      }
    }
  ],
  "masking_alerts": [
    {
      "band": "upper_mid_2k_4k",
      "tracks": ["trk_01", "trk_02"],
      "overlap_db": -0.6,
      "severity": "high"
    }
  ]
}