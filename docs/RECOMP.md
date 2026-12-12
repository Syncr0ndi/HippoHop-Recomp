# 16-bit x86 → C recompiler

```
python tools/x86/x86map.py <game folder> --export src/recomp/hippo_map.c   # code map (addresses only)
cmake --build out
out/hippo_boot_test <game folder>        # recompiled (default) — HIPPO_INTERP=1 for the interpreter
```

## Pipeline
1. **Code map** (`tools/x86/x86map.py`, see [PLATFORM.md](PLATFORM.md)): every instruction start
   and entry label of the game's 12 code segments. Exported as `src/recomp/hippo_map.c`:
   bitmaps and offsets only, no game bytes. `tools/x86/seeds.txt` adds entries that are only
   reached through run-time pointers (found with `HIPPO_SEED_LOG`, below).
2. **Generator** (`src/recomp/x86gen.c`), at every start, after the modules are loaded: decodes the
   *loaded* code (relocations applied, prologues fixed up as Windows does) at the map's instruction
   starts and writes C. Each segment is split into C functions at the map's function starts; each
   function begins with `switch (c->ip)` over its labels (function starts, jump targets, return
   points, map labels), so it can be entered at any of them.
3. **TinyCC** (`libtcc.dll`, `src/recomp/recomp.c`) compiles the C in memory (~0.2 s for ~7 MB of
   C) and the entry table fills `c->code_tab` (per selector: offset → C function).

## Execution model
* Instructions are emitted the way the interpreter's `step()` runs them, with the same helpers
  from `x86.h`, so both define one behaviour. Six system instructions (LAR/LSL) are handed to
  the interpreter one at a time (`x86_step`).
* **Calls** push the real return address, run the callee's C function, then continue only if
  CS:IP is the return address; otherwise the function returns and the dispatcher continues (always
  correct, even for code that plays with return addresses). Calls into Windows run the API
  handler directly. Calls through pointers use `x86_run_until` (dispatch until CS:IP is the return
  address *and* SP shows it was popped, so recursion through the same call site is safe).
* **Jumps** inside a function are `goto`; to another function they are bounded nested calls
  (TinyCC has no guaranteed tail calls), after which the dispatcher takes over.
* **Sync points**: after every taken transfer to game code (jump, call, return, far transfer)
  both the interpreter and recompiled code run `x86_sync_check`, which delivers timer callbacks
  every 20 000 cycles. Every instruction counts `insns++` and `cycles -= 2` in both.
* **Fallback**: code that isn't in the map runs in the interpreter, which hands back to recompiled
  code at the first entry it reaches after a transfer.

## Verification
* `HIPPO_DETERMINISTIC=1` derives every clock the game can read (timeGetTime, GetTickCount, DOS
  date/time) from the instruction count, so a run is repeatable. `HIPPO_DIGESTS=1` prints a frame
  digest every 25 frames. **The interpreter and recompiled code produce identical digests and
  instruction counts** (1,764,196,599 instructions over 400 frames of intro; identical through the
  start of level 1 with scripted input). Use a fresh copy of the game folder for each run (the game
  writes its settings and scores there).
* `HIPPO_INTERP_PROFILE=1` reports where the interpreter is still entered; `HIPPO_SEED_LOG=file`
  appends those entries as mapper seeds. After adding the seeds: **0 interpreted instructions**
  in the intro, and none in two minutes of scripted play in the game window.
* `HIPPO_GEN_STATS=1` prints generator statistics; `HIPPO_GEN_DUMP=file` saves the generated C.

## Numbers
12 segments, 1,154 C functions, 10,146 labels, 63,330 instructions, ~6.9 MB of C;
generate ~100 ms + compile ~190 ms per start.
