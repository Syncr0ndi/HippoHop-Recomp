# Hippo Hop: what the original program is

Facts established from the player's own disc with `tools/ne/ne_dump.py` and `tools/x86/x86map.py`.
No game bytes are quoted here.

## The disc

- Hybrid CD: an ISO 9660 part with the Windows version (about 33 MB) and an Apple partition map
  with the Mac version. No CD audio tracks.
- `AUTORUN.INF` starts `WIN95\LAUNCH.EXE` (a small 32-bit PE autorun helper). The installer is
  InstallShield 3 (16-bit). Neither is needed by the port.
- The game lives in `HIPPOHOP\`.

| File | Role |
|---|---|
| `T&PHIPPC.EXE` | Main program, module `JUNGLE`: 7th Level **Runtime Player 1.2** (1996), a script interpreter |
| `JUNGU02.DLL` | Utils Library 1.2: memory manager (MicroQuill SmartHeap), maths (sine, angle, collide, square root), paths, huge-memory copies, debug |
| `JUNGA02.DLL` | Audio Library 2.2: wave playback through `waveOut*`, MIDI through `midiOut*`, mixing |
| `JUNGS02.DLL` | Sprite Library 1.2: sprites, palettes, blits to the window (`StretchDIBits`/`SetDIBitsToDevice`), "DirectDraw" init stubs |
| `JUNGR02.DLL` | Resource Library 1.2: reads the `7LB` resource libraries (open, index, load, expand bitmaps, palettes, wave and MIDI events, scripts, variables, strings) |
| `*.BIN` | `7LB` resource libraries: scripts, graphics, palettes, sounds, music. `T&PHIPPC.BIN` (main), `JUNGINT1`, `JUNGHIPP`, `JUNGPRTY`, `JUNGSING`, `JUNGCRED` |
| `JUNGLE.BMP`, `SETUP01.WAV`, `TEST01.MID`, `HYENA.TTF/.FOT` | Installer / wallpaper / sound test / font |
| `HIPPOHOP.TXT` | Readme (system requirements: 486/33, 8 MB, 256 colours, Windows 3.1 or 95) |
| `JOYSTICK\` | Windows 3.1 joystick driver, not needed |

The main program's message strings show the engine's own errors (script command failed, out of
timers, too many 'run' messages, ...) and settings read from `7THLEVEL.INI` (`Mode640`, `LoMem`,
`AltTab`, `Debug`, `MaxJoySticks`, `Timeout`).

## Why it doesn't run today

Every module is a **16-bit Windows 3.1 NE executable** (expected Windows version 3.10). 64-bit
Windows has no 16-bit subsystem (NTVDM), so the game cannot start at all.

## Code

| Module | Code segments | Code bytes | Decoded | Instructions | Functions |
|---|---|---|---|---|---|
| JUNGLE (EXE) | 4 | 84,206 | 97.1% | 32,058 | 509 |
| JUNGU02 | 5 | 22,377 | 87.4% | 8,303 | 183 |
| JUNGA02 | 1 | 17,543 | 99.0% | 6,491 | 174 |
| JUNGS02 | 1 | 30,978 | 98.7% | 12,149 | 196 |
| JUNGR02 | 1 | 10,426 | 98.8% | 4,238 | 90 |
| **Total** | 12 | **165,530** | **96.4%** | **63,239** | **1,152** |

Mapper result: **0 conflicts, 0 overlapping instructions.** What is left undecoded is mostly data
inside code segments (x87 constant tables, SmartHeap error strings, padding) plus a few helpers that
are reached only through function pointers (floating-point runtime, memory copy); the interpreter
fallback covers those at run time, and run-time traces will turn them into seeds.

Compiler: Microsoft C/C++ 7/8 for Windows, large model. Recognisable patterns:
- Far functions start with `PUSH DS; POP AX; NOP; INC BP; PUSH BP; MOV BP,SP; PUSH DS; MOV DS,AX`
  (or `MOV AX,DS` variant) and end with `DEC BP` before `RETF`. Some modules use `ENTER n,0`.
- `switch` → `CMP AX,n; JA default; ADD AX,AX; XCHG AX,BX; JMP CS:[BX+table]`; the table follows
  the jump. The main program has a **155-entry** switch at `2:101B`: the script command dispatcher.
- Two kinds of far-call fixups: a full far pointer, or the offset written in the instruction with
  only the selector fixed up.

Instruction set: 8086/286 plus some **386** instructions in 16-bit code: 1,021 instructions with a
32-bit operand size, `MOVZX`/`MOVSX`, `SHRD`, `LFS`, `PUSHFD`/`POPFD`, and string moves/stores with
**32-bit addressing** (`ESI`/`EDI`, for huge memory blocks). **x87** floating point appears only in
`JUNGU02` (≈130 instructions, with 207 WIN87EM OS fixups that the Windows loader used to rewrite for
machines without an FPU; the port runs them as real FPU instructions).

## The Windows 3.1 functions the game uses

The modules call about 200 Windows functions and about 155 functions of each other.

| Module | Count | Used for |
|---|---|---|
| KERNEL | 53 | Global/local memory, selectors and huge pointers (`__AHINCR`, `__AHSHIFT`, `__WINFLAGS`), `DOS3Call` (INT 21h file I/O), `OpenFile`, profile `.ini` strings, `LoadLibrary`/`GetProcAddress`, module/task info |
| USER | 72 | One window and its message loop, painting, palette realisation, cursor, capture, timers through messages, `wvsprintf`, string helpers, `MessageBox` |
| GDI | 37 | DIB blits (`StretchDIBits`, `SetDIBitsToDevice`, `GetDIBits`), palettes (`CreatePalette`, `AnimatePalette`), DCs, pens/brushes, printing (`StartDoc`... for the print feature) |
| MMSYSTEM | 37 | `waveOut*`, `midiOut*`, `aux*` volume, `joy*`, `mmio*` file I/O, `timeSetEvent`/`timeGetTime`, `mciSendCommand` |
| SHELL | 2 | `ShellExecute`, `ExtractIcon` |
| TOOLHELP | 1 | `MemManInfo` |
| WIN87EM | 1 | `__fpMath` (FPU emulator entry, only initialisation) |

Ordinals and argument sizes for these come from `tools/ne/win16_api.txt` (built from the Wine
project's `.spec` files with `tools/ne/make_api_table.py`).

## Plan for the port (static recompilation)

```
player's HIPPO_HOP.iso ──first run: read ISO 9660, check files──▶ assets\hippohop\ (on the player's PC)
                                               │
                         code generator (C, built into the exe) + shipped code map
                                               │
                       C source in memory ──TinyCC──▶ native code (each launch)
                                               │
   game code (EXE + 4 DLLs): recompiled 16-bit x86 ◀─dispatcher─▶ interpreter fallback
   Windows 3.1 API (KERNEL/USER/GDI/MMSYSTEM/...): our own C code on SDL2 + winmm
```

- **Memory model:** a flat host buffer with a Windows-style LDT. Every selector maps to a base and a
  limit; huge blocks get consecutive selectors 8 apart (`__AHINCR = 8`), so 16:16 huge-pointer
  arithmetic and the 32-bit-offset string moves both work.
- **Module loader in C:** loads the 5 NE modules from the player's files, allocates selectors per
  segment, applies relocations; imports between the game's own modules link directly, imports from
  Windows modules go to thunks that call our API implementations.
- **Calls into Windows:** Pascal calling convention: the thunk reads arguments from the 16-bit
  stack, runs the C implementation, pops the arguments and returns like `RETF n`. Callbacks (window
  procedures, timer and wave callbacks) are entered through the dispatcher.
- **Display:** 640×480, 256 colours: DIB blits go into an 8-bit framebuffer with the current
  palette; SDL2 presents it scaled.
- **Sound:** `waveOut` → SDL audio queue; `midiOut` → Windows' own MIDI synth through winmm
  (native, no emulation) or a SoundFont synth later.
- **Files:** `DOS3Call`/`OpenFile`/`mmio*` read from `assets\hippohop\`, the game's own folder.
