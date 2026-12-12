# Roadmap

Phases follow the LOHT playbook, adapted from an arcade board to a Windows 3.1 program. Each ends
with an acceptance test.

| # | Phase | Acceptance test | State |
|---|---|---|---|
| 0 | Repo, privacy, `.gitignore` | noreply email on every commit; disc files ignored | done |
| 1 | Identify the program (NE modules, imports, ISO) | every file has a known role ([PLATFORM.md](PLATFORM.md)) | done |
| 2 | NE parser with relocations, Win16 API table | all fixups resolved to a segment or a named import | done |
| 3 | Decoder (286/386/x87 in 16-bit code) + mapper | 0 conflicts, 0 overlapping instructions | done (96.4% decoded) |
| 4 | ISO 9660 reader + asset setup | files found and checked in the player's ISO | done |
| 5 | Runtime: LDT/selectors, CPU state (32-bit regs, x87), interpreter | interpreter runs the entry code of all 5 modules | done (interpreter) |
| 6 | NE loader in C: segments, relocations, imports → thunks, DLL init (`LIBMAIN`) | all DLLs initialise, `WinMain` reached | done |
| 7 | Windows API layer, part 1: KERNEL (memory, files, `DOS3Call`, profile) | resource libraries open, scripts load | done |
| 8 | USER/GDI on SDL2: window, messages, palette, DIB blits | title screen in a PNG from the headless test | done |
| 9 | MMSYSTEM: waveOut, midiOut, timers, joystick | music and effects in a WAV recording | done (wave output via SDL audio; MIDI via the Windows synth) |
| 10 | Code generator (Python reference + C port) and TinyCC | generated code ≡ interpreter, 0 tail calls to unknown labels | done: generator in C at run time + TinyCC; identical digests vs interpreter ([RECOMP.md](RECOMP.md)) |
| 11 | Game app: input, scaling, fullscreen, settings | playable | done (test build) |
| 12 | Release: launcher picks the `.iso`; scans (no game bytes, no personal paths) | fresh-folder setup works; played to the end | v0.1.0 beta released (fresh-folder setup works, 0 game bytes, 0 personal paths); played through level 5 |
