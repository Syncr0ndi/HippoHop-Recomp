<p align="center">
  <img src="docs/images/logo.svg" alt="Hippo Hop Recomp" width="620">
</p>

<p align="center">
  <b>Disney's 1996 Windows game <i>Timon &amp; Pumbaa's Hippo Hop</i>, recompiled to run natively on Windows 10 and 11.</b><br>
  No emulator, no game files included &mdash; bring your own CD image, and the game builds itself on your PC.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/platform-Windows%2010%20%7C%2011-0078D6?style=for-the-badge" alt="Platform: Windows 10 | 11">
  <img src="https://img.shields.io/badge/status-beta-orange?style=for-the-badge" alt="Status: beta">
  <img src="https://img.shields.io/badge/license-MIT-2ea44f?style=for-the-badge" alt="License: MIT">
  <img src="https://img.shields.io/badge/written%20in-C-555555?style=for-the-badge" alt="Written in C">
</p>

<!-- Game screenshots are not included on purpose: they would be Disney's artwork. The setup window is this project's own. -->

> [!IMPORTANT]
> **This project contains no game data.** You need your own copy of the original Windows CD,
> *Disney's Hot Shots: Hippo Hop* (1996), as a disc image (**`.iso`**). Please only use a copy you
> are legally entitled to use. Don't ask for the game files here.

> [!NOTE]
> **Beta:** the game plays, looks and sounds right and has been played through level 5 with every
> menu working, but nobody has finished it yet (it's hard!). If it ever closes with an error, it
> writes `hippohop_crash.log` next to the game &mdash; please open an issue and attach it.

---

## ✨ Highlights

- 🦛 **The real game, natively** &mdash; the original 16-bit program (7th Level's game engine and its four
  libraries) is translated into C and compiled to native x86-64 code. No DOSBox, no Windows 3.1
  emulator, nothing to install.
- 🔒 **Ships nothing copyrighted** &mdash; the download contains only this project's own code. On the
  first start you pick your disc image; the game checks it and copies the files it needs.
- ⚡ **Builds itself in a third of a second** &mdash; every start, the game code is regenerated from your
  own files and compiled in memory by an embedded compiler (TinyCC).
- 🎯 **Exact** &mdash; the recompiled code is checked against a reference interpreter instruction by
  instruction: identical screens over 10 billion instructions of intro and gameplay.
- 🪟 **The Windows 3.1 it expects** &mdash; window, 256-colour palette tricks, DIB graphics, TrueType
  text, timers, sound output and files are re-implemented in C on top of SDL2.
- 🖥️ **Comfortable on a modern PC** &mdash; the 640 × 480 game scales to fit your screen with sharp
  pixels, Alt+Enter for fullscreen, the game's own cursors, and every feature of the original:
  save/load, Top 10, two players, and Timon &amp; Pumbaa's *boss key* (F11).

## 🚀 Getting started

1. Download the latest release from the [**Releases**](../../releases) page and unzip it anywhere.
2. Start **`hippohop.exe`** (keep `libtcc.dll` next to it).
3. Click **Choose disc image…** and select your disc image.
4. The game checks the image, copies its files to an `assets` folder next to `hippohop.exe`, and
   you're ready to play. Your image is only read &mdash; never changed, moved or deleted.

From then on the game starts straight away.

<p align="center">
  <img src="docs/images/setup-window.png" alt="The first-start setup window" width="480"><br>
  <sub>The setup window you see on the first start.</sub>
</p>

> [!TIP]
> Windows may show *"Windows protected your PC"* for a newly downloaded program. Click
> **More info → Run anyway**. The game isn't code-signed, which is normal for free hobby projects.

## 🎮 Controls

The original game's controls:

| Action | Keyboard |
|---|---|
| Jump forward / backward | `↑` / `↓` |
| Move left / right | `←` / `→` |
| Jump left / right | `←` / `→` + `X` or `Space` |
| Move / jump farther | `Z` |
| Options banner (rules, new game, save, load, Top 10, exit) | `Esc` |
| Boss key | `F11` |
| Fullscreen *(added by this port)* | `Alt` + `Enter` |

The mouse works in the menus and banners, as in the original. Set the sound volume with `volume` in `hippohop.ini`.

## ⚙️ Settings

`hippohop.ini` is created next to `hippohop.exe` on the first start. Edit it with Notepad while the game is closed:

| Setting | Values |
|---|---|
| `window_scale` | `0` = largest size that fits your screen, or `1` – `6` (`2` = 1280 × 960) |
| `fullscreen` | `0` / `1` |
| `smooth` | `0` = sharp pixels, `1` = smooth scaling |
| `volume` | `0` – `200` (percent) |

## 🛠️ How it works

```mermaid
flowchart LR
    A["Your disc image<br>(.iso)"] -->|"first start: check<br>and copy the game files"| B["assets\hippohop\<br>(on your PC)"]
    B --> C["Code generator<br>(built into hippohop.exe)"]
    C -->|"~7 MB of C"| D["TinyCC<br>(libtcc.dll)"]
    D -->|"native x86-64,<br>in memory"| E["🦛 Game"]
    F["Windows 3.1 functions<br>re-implemented on SDL2"] --> E
```

The game is a 16-bit Windows 3.1 program, which 64-bit Windows can't start at all. This project
mapped all of its 1,154 functions (63,330 instructions) and turns each instruction into equivalent
C. The download contains only the *map* (instruction addresses and structure &mdash; no game bytes)
plus the generator; your own copy supplies the actual instructions, so the finished game code only
ever exists on your PC. The ~200 Windows functions the game calls are this project's own C code.

More detail: [program and port notes](docs/PLATFORM.md) · [recompiler design](docs/RECOMP.md) ·
[roadmap](docs/ROADMAP.md)

## 🧱 Building from source

You need Windows, Python 3, CMake, Ninja and LLVM-MinGW (clang). CMake downloads SDL2 and TinyCC
itself. See the [**development guide**](docs/DEVELOPMENT.md) for the full steps, tools and tests.

## ❓ FAQ

**Where do I get the `.iso`?**
This project can't help with that. Make an image of a CD you own (for example with ImgBurn) and
pick that.

**It says "This file can't be used".**
The image isn't the Windows Hippo Hop disc &mdash; the message says what's missing (the game lives
in the disc's `HIPPOHOP` folder).

**Is this an emulator?**
No. The game's own program is recompiled to native code and the Windows functions it uses are
re-implemented. A reference interpreter is kept only as a safety net for code the map might have
missed, and for testing; in normal play it runs nothing.

**Can I share my `assets` folder?**
No &mdash; it contains the game's files. Share only the release zip.

## 🙏 Credits & licence

- *Disney's Hot Shots: Hippo Hop* &copy; 1996 Disney Interactive, developed by 7th Level. *Timon &amp; Pumbaa*
  and *The Lion King* are trademarks of Disney. This is an unofficial, non-commercial fan project, not
  affiliated with or endorsed by Disney or 7th Level. If a rights holder asks for it to be taken down, it will be.
- Win16 function ordinals and argument sizes come from the [Wine](https://www.winehq.org/) project's `.spec` files.
- [SDL2](https://www.libsdl.org/) (zlib) · [TinyCC](https://github.com/TinyCC/tinycc) (LGPL-2.1, shipped as a replaceable `libtcc.dll`)
- Developed with assistance from [Claude](https://claude.com/claude-code) by Anthropic.

This project's own code is released under the [MIT licence](LICENSE) &copy; 2026 Syncr0ndi.
The licence covers only this project's code &mdash; not the game itself.
