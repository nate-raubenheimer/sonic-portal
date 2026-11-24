# pocketfft (vendored)

`pocketfft_hdronly.h` and `LICENSE.md` are unmodified copies from the `cpp` branch of
https://github.com/mreineck/pocketfft at commit `4d865cba24359b05b37da4e75aee24498c3b78e7`.
The licence is BSD-3-Clause, in `LICENSE.md` and at the top of the header.

| File | SHA-256 |
| --- | --- |
| `pocketfft_hdronly.h` | `518a95c552aeaee352aa30122137cd9e135d23c91e2863d9272aaa758744c86d` |
| `LICENSE.md` | `a85ca13fdf90160b64a0698215868c13b74d835ad0a4e2ba44713b8c5058a056` |

`core/src/analyzer/bands.cpp` includes the header with `POCKETFFT_NO_MULTITHREADING`, because `sp-core` starts no
threads. To update, copy both files from a newer commit and update this table.
