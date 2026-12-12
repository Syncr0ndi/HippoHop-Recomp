# Development guide

## Tools

- Windows 10/11, [LLVM-MinGW](https://github.com/mstorsjo/llvm-mingw) (clang, UCRT), CMake ≥ 3.20, Ninja
- Python 3.12 with Pillow (analysis tools and checks only)
- Your own copy of the game: the disc image, or its `HIPPOHOP` folder (never committed; `.gitignore`
  blocks `*.iso`, `HIPPO_HOP/`, `assets/` and `build/`)

## Build

```
cmake -S . -B out -G Ninja
cmake --build out
```

CMake downloads SDL2 2.30.9 (linked statically) and TinyCC (built as `libtcc.dll`). Outputs:

| File | What |
|---|---|
| `out/hippohop.exe` + `out/libtcc.dll` | the game |
| `out/hippo_boot_test.exe` | headless test: runs the game without a window, PNGs, digests, scripted input |
| `out/hippo_alu_test.exe` | checks the CPU helpers against the host processor |

Set up a game folder once: `out/hippohop.exe --setup <disc.iso>` writes `out/assets/hippohop`
(or use any folder holding the disc's `HIPPOHOP` files).

## Analysis tools

```
python tools/ne/ne_dump.py <game folder>                       # NE modules, imports, relocations
python tools/x86/x86map.py <game folder> --listing             # code map + disassembly in build/map/
python tools/x86/x86map.py <game folder> --export src/recomp/hippo_map.c   # code map for the recompiler
```

`tools/x86/seeds.txt` holds extra entry points (addresses only) found at run time.

## Tests

All test switches are environment variables.

**Headless boot test** (`hippo_boot_test <game folder>`):

| Variable | Effect |
|---|---|
| `HIPPO_FRAMES=n` | stop after n presented frames |
| `HIPPO_STOP_MS=n` | stop after n ms of game time |
| `HIPPO_SHOTS=dir`, `HIPPO_SHOT_EVERY=n` | save a PNG every n frames |
| `HIPPO_DETERMINISTIC=1` | every clock the game reads comes from the instruction count: runs repeat exactly |
| `HIPPO_DIGESTS=1` / `HIPPO_CHECK_MS=n` | frame digest every 25 frames / checkpoint every n ms of game time |
| `HIPPO_INPUT="ms:click x y; ms:down VK; ms:up VK; ms:key VK"` | scripted input (game time) |
| `HIPPO_INTERP=1` | reference interpreter only (no recompiled code) |
| `HIPPO_INTERP_PROFILE=1`, `HIPPO_SEED_LOG=file` | where the interpreter still runs; append those entries as mapper seeds |
| `HIPPO_GEN_STATS=1`, `HIPPO_GEN_DUMP=file` | recompiler statistics / save the generated C |
| `HIPPO_WAV=file.wav` | record the game's sound output |
| `HIPPO_APITRACE=1` | log every Windows call |

**Recompiled ≡ interpreter** (the main regression test): copy the game folder twice (the game
writes its settings and scores there), then run the same script in both modes and compare:

```
HIPPO_DETERMINISTIC=1 HIPPO_CHECK_MS=1000 HIPPO_STOP_MS=200000 HIPPO_INTERP=1 out/hippo_boot_test copyA > a.txt
HIPPO_DETERMINISTIC=1 HIPPO_CHECK_MS=1000 HIPPO_STOP_MS=200000             out/hippo_boot_test copyB > b.txt
```

Every checkpoint (screen digest and instruction count) must match.

**Game window** (`hippohop.exe`): `HIPPO_SHOTS=dir` + `HIPPO_SHOT_MS=n` (frames with the cursor),
`HIPPO_INPUT` (same script format, real time; also `ms:move x y` and `ms:quit`), `HIPPO_STATS=1`
(frames, message polls and instructions per second).

## Release

```
python tools/make_release.py <game folder> v0.1.0-beta
```

Builds `dist/HippoHop-<version>/` and `dist/hippohop-<version>-windows-x64.zip`, and fails if any release
file contains a byte sequence from the game's files or a personal path. Then test the zip like a
downloader: unpack it into an empty folder and run it with `PATH` limited to `C:\Windows`.

## Privacy

Commits use the GitHub noreply address. Binaries are built with `-ffile-prefix-map` (no build
folders inside) and the release binaries are stripped.
