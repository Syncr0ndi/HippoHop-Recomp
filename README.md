# HippoHop-Recomp

**Beta (v0.1.0).** A native Windows port of the 1996 Windows 3.1 game *Timon & Pumbaa's
Hot Shots Hippo Hop* (7th Level / Disney Interactive), made by statically recompiling the
original 16-bit program to C. No emulator, no game files included.

> [!IMPORTANT]
> **This project contains no game code, data or assets.** You need your own copy of the original
> CD. On first start the game asks for your disc image (`.iso`), reads the files it needs from it
> and keeps them on your PC. Nothing from the disc is ever uploaded here.

## Why

The original game is a 16-bit Windows 3.1 program. 64-bit Windows cannot run 16-bit programs at
all, so the game no longer starts on a modern PC.

## How it works

- The game's 16-bit x86 code (the 7th Level "Runtime Player" and its four libraries) is translated
  to C on the player's PC at every launch and compiled in memory, like
  [LOHT-Recomp](https://github.com/Syncr0ndi/LOHT-Recomp).
- The Windows 3.1 functions the game calls (window, graphics, sound, MIDI, files, timers) are
  re-implemented in C on top of SDL2.
- The game's own scripts and assets run unchanged from your disc.

Details: [docs/PLATFORM.md](docs/PLATFORM.md) · Recompiler: [docs/RECOMP.md](docs/RECOMP.md) · Progress: [docs/ROADMAP.md](docs/ROADMAP.md)

## Status

| Step | State |
|---|---|
| Analyse the disc and program format | done |
| Map the game code (decoder + mapper) | done: 96.4% of 165 KB decoded, 0 conflicts |
| Module loader, memory model, CPU runtime (interpreter) | done: all DLLs initialise, the game runs |
| Windows 3.1 API layer (KERNEL, USER, GDI, MMSYSTEM) | done for everything the game uses so far |
| Recompiler (16-bit x86 → C) | done: the game runs as native code compiled at start; identical to the interpreter frame for frame ([RECOMP.md](docs/RECOMP.md)) |
| Game window (SDL2), keyboard/mouse, cursor, sound | done |
| Launcher (pick your `.iso`) | done: first-run setup copies the game files from your image |
| Release | v0.1.0 beta: played through level 5 with every menu, save/load, high scores and two players working |
| Play-through to the end | next |

## Playing

Download the zip from [Releases](https://github.com/Syncr0ndi/HippoHop-Recomp/releases), unpack it
anywhere and run `hippohop.exe` (keep `libtcc.dll` next to it). On first start it asks for your disc image (`.iso`) and copies the game's
files to `assets\hippohop` next to the exe (or: `hippohop.exe --setup <disc.iso>`).
Controls are the original game's (arrow keys, X/Space, Z, Esc for the options banner);
Alt+Enter toggles fullscreen. Settings live in `hippohop.ini`.

## Building

LLVM-MinGW (clang), CMake and Ninja; SDL2 is downloaded and linked statically.

```
cmake -S . -B out -G Ninja
cmake --build out          # out/hippohop.exe, out/hippo_boot_test.exe, out/hippo_alu_test.exe
```

## Building the tools

Python 3.12. With the disc's `HIPPOHOP` folder (never committed):

```
python tools/ne/ne_dump.py <path>\HIPPOHOP          # module report  -> build/ne/report.txt
python tools/x86/x86map.py <path>\HIPPOHOP --listing # code map       -> build/map/
```

## Legal

Unofficial, non-commercial fan project, not affiliated with or endorsed by Disney or 7th Level.
*Timon & Pumbaa*, *The Lion King* and *Hippo Hop* are trademarks of their respective owners. The MIT
licence covers only this project's own code. If a rights holder asks for this project to be taken
down, it will be.
