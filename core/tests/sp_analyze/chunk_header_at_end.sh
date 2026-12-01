#!/usr/bin/env bash
# chunk_header_at_end.sh <sp-analyze> <out dir>: a 16-bit stereo WAV of one frame whose last 8 bytes are a
# LIST chunk header with no body. sp-analyze must read the frame and print its metrics.
set -euo pipefail
mkdir -p "$2"
wav=$2/chunk_header_at_end.wav
{
	printf 'RIFF\060\000\000\000WAVE'
	# fmt: PCM, 2 channels, 48000 Hz, 192000 bytes/s, block 4, 16 bits
	printf 'fmt \020\000\000\000\001\000\002\000\200\273\000\000\000\356\002\000\004\000\020\000'
	printf 'data\004\000\000\000\000\100\000\300'   # one frame: +0.5, -0.5
	printf 'LIST\004\000\000\000'                   # the file ends here
} > "$wav"
[ "$(wc -c < "$wav" | tr -d ' ')" = 56 ] || { echo "FAIL  the test file is not 56 bytes"; exit 1; }
out=$("$1" "$wav")
grep -q '"lufs"' <<< "$out" || { echo "FAIL  no metrics in: $out"; exit 1; }
echo "ok    read a WAV that ends right after a chunk header"
