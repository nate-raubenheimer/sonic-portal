# Load the plug-ins in a DAW

A user inserts SP Track on each track and SP Master on the master bus, in any of VST3, AU or CLAP. The instances come up at the session's rate and block size, keep running through transport, tempo, naming and colour changes and chain edits, and go away cleanly when removed or when the DAW quits.

## Sub-features

- `load-insert` inserts SP Track on 4 tracks and SP Master on the master, per format.
- `load-prepare` prepares every instance at 48 kHz with 512-sample blocks while REAPER plays.
- `load-edit` survives loop, play, stop, tempo, rename, recolour, a JSFX inserted ahead and automated, and a delete and re-insert.
- `load-unload` destructs every instance, the deleted one included, by the time REAPER quits.

## How to get to it (user POV)

- In REAPER, open the FX browser on a track and choose `SP Track (Sonic Portal)` under VST3, AU or CLAP.
- Choose `SP Master (Sonic Portal)` on the master track.
- Remove the FX from the chain, or quit REAPER.

## Driving it with verify/reaper/run.sh

Preconditions:

- `verify/reaper/run.sh --doctor` reports every row ok.

- **All formats.** Run `verify/reaper/run.sh load`. The table shows, per variant, `5 track <fmt> constructed`, `1 master <fmt> constructed`, `every instance prepared at 48000 Hz, 512`, `every instance destructed`, `driver ran every step` and `reaper quit cleanly`, all PASS. Exit status 0.
- **While playing.** In the same table, `running: 4 track <fmt> constructed` and `running: every instance prepared at 48000 Hz, 512` PASS. The scenario reads the live logs mid-run, while REAPER is still playing.
- **Edits took effect.** Read `verify/runs/load/latest/fmt=<fmt>/driver.jsonl`. The `rename` line reads back `Lead Vox (renamed)`, `tempo` reads back `100`, `insert_fx` on track 2 reads back index `0`, and `automate` reads back `points: 2`.
- **One format.** Run `verify/reaper/run.sh load fmt=au`. Only the `fmt=au` variant runs.

## Gotchas

- The construct count is 5 tracks, not 4: the delete and re-insert on the last track makes a fifth instance.
- REAPER's `Undo_CanUndo2` text depends on REAPER's version. The scenario logs it but does not assert it.
- A format that REAPER cannot find makes `insert_fx` fail with index `-1`. Run `--doctor`, then delete and re-warm the kit config if a bundle ID changed.
