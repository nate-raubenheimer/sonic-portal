# Load the AUs out of process

Logic on Apple Silicon loads AUv2 effects out of process, inside Apple's AUHostingService. A user who inserts SP Master and SP Track in Logic gets working instances there. The tiny AU host stands in for Logic.

## Sub-features

- `auhost-oop` loads SP Master and 2 SP Tracks inside AUHostingService, not in the host process.
- `auhost-prepare` prepares every instance at 48 kHz with 512-frame blocks and renders for the requested time.
- `auhost-inproc` loads the same units into the host process, as the baseline.

## How to get to it (user POV)

- In Logic, insert `Sonic Portal > SP Master` on the stereo output and `Sonic Portal > SP Track` on tracks.

## Driving it with verify/auhost/run.sh

Preconditions:

- The AUs are installed, and `auval -v aufx Trck Sonp` and `auval -v aufx Mstr Sonp` pass.
- `swiftc` is on PATH. The first run builds `verify/auhost/build/auhost`.

- **Out of process.** Run `verify/auhost/run.sh`. `2 track au constructed`, `1 master au constructed`, `every instance prepared at 48000 Hz, 512`, `every instance destructed`, `auhost exited cleanly` and `instances ran outside the host process` PASS. Exit status 0.
- **Named tracks.** Run `verify/auhost/run.sh m "t:Lead Vocal" "t:Bass" "t:Drums"`. The track construct row expects 3.
- **In process.** Run `verify/auhost/run.sh --inproc`. The out-of-process row is absent and the rest PASS.

## Gotchas

- AUHostingService is Apple's and shared. The kit collects logs written after the run started, so a hand-launched Logic with the debug-log switch on can add instances to the count.
- A freshly installed AU may be invisible until the AudioComponentRegistrar refreshes. Run `killall -9 AudioComponentRegistrar` only on a machine you own, then retry.
