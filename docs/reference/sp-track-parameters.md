# SP Track parameters and plug-in identity

SP Track's host parameters are the user layer. They are the values the human sets and the DAW saves and automates. The agent never writes them. Agent moves live in a separate layer in the plug-in state. See [the explanation](../explanation/how-it-fits-together.md#two-layers-per-control).

Source: [`juce/track/TrackParams.cpp`](../../juce/track/TrackParams.cpp), with ranges from [`core/include/sp/units.h`](../../core/include/sp/units.h).

## Parameter IDs are permanent

Hosts save and automate parameters by ID. Once a project saves an SP Track, a changed ID, range, or order breaks that project. Every parameter uses `juce::ParameterID` version 1.

## Parameters in host order

| Index | ID | Name | Unit | Range | Default | Knob scale |
|---|---|---|---|---|---|---|
| 0 | `level` | Level | dB | -60 to +12 | 0 | linear |
| 1 | `pan` | Pan | none | -1 to +1 | 0 | linear |
| 2 | `width` | Width | dB | -24 to +6 | 0 | linear |
| 3 | `band1_freq` | Band 1 Freq | Hz | 20 to 20000 | 100 | log |
| 4 | `band1_gain` | Band 1 Gain | dB | -15 to +15 | 0 | linear |
| 5 | `band1_q` | Band 1 Q | none | 0.2 to 10 | 0.71 | log |
| 6 | `band2_freq` | Band 2 Freq | Hz | 20 to 20000 | 300 | log |
| 7 | `band2_gain` | Band 2 Gain | dB | -15 to +15 | 0 | linear |
| 8 | `band2_q` | Band 2 Q | none | 0.2 to 10 | 0.71 | log |
| 9 | `band3_freq` | Band 3 Freq | Hz | 20 to 20000 | 1000 | log |
| 10 | `band3_gain` | Band 3 Gain | dB | -15 to +15 | 0 | linear |
| 11 | `band3_q` | Band 3 Q | none | 0.2 to 10 | 0.71 | log |
| 12 | `band4_freq` | Band 4 Freq | Hz | 20 to 20000 | 3000 | log |
| 13 | `band4_gain` | Band 4 Gain | dB | -15 to +15 | 0 | linear |
| 14 | `band4_q` | Band 4 Q | none | 0.2 to 10 | 0.71 | log |
| 15 | `band5_freq` | Band 5 Freq | Hz | 20 to 20000 | 10000 | log |
| 16 | `band5_gain` | Band 5 Gain | dB | -15 to +15 | 0 | linear |
| 17 | `band5_q` | Band 5 Q | none | 0.2 to 10 | 0.71 | log |
| 18 | `bypass` | Bypass | on or off | | off | |

## What each parameter does

- `level` is the strip's gain.
- `pan` runs from hard left (-1) through centre (0) to hard right (+1). Hosts show it as `L100`, `C`, and `R100`, and accept typed text in the same form.
- `width` is the side-channel gain of mid-side processing. 0 dB leaves the stereo image alone, a negative value narrows it, and a positive value widens it.
- Band 1 is a low shelf, bands 2 to 4 are bells, and band 5 is a high shelf. The filters are RBJ biquads ([`core/include/sp/strip.h`](../../core/include/sp/strip.h)).
- `bypass` sets level, pan, width, and every EQ gain to neutral. It keeps the EQ frequencies and Qs, so a bypass toggle ramps only gains.

## Value grid

Every value sits on a grid that survives the host's 0 to 1 range, so a saved project restores each value bit for bit.

- Linear parameters step by 0.01 (dB or pan units).
- Log parameters (frequency and Q) keep 4 significant digits.

## Plug-in identity

These values are also permanent once a project saves an instance. Source: [`juce/CMakeLists.txt`](../../juce/CMakeLists.txt).

| | SP Track | SP Master |
|---|---|---|
| Formats | VST3, AU, CLAP | VST3, AU, CLAP |
| Plug-in code | `Trck` | `Mstr` |
| Manufacturer code | `Sonp` | `Sonp` |
| Bundle and CLAP ID | `io.github.nate-raubenheimer.sonic-portal.track` | `io.github.nate-raubenheimer.sonic-portal.master` |
| AU type | `aufx` (effect) | `aufx` (effect) |
| Parameters | the table above | none |
| Editor window | none yet (P36) | none yet (P35) |

SP Master passes audio through unchanged. It does not host the hub yet. That arrives with P34 in the [M1 plan](../plan/m1.md#p34-master-plugin-hosts-the-hub).
