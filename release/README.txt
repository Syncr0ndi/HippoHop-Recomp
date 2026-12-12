Hippo Hop (HippoHop-Recomp) - test build
=========================================

A native Windows port of Timon & Pumbaa's Hippo Hop (1996). No game files are included:
you need your own copy of the original CD as a disc image (.iso).

How it works: at every start the game's original 16-bit code, read from your own copy, is
translated to C and compiled into native code in memory (about a third of a second). No
emulator is used. Keep libtcc.dll next to hippohop.exe: it is the C compiler that does this.

First start
  Run hippohop.exe, click "Browse for the .iso..." and pick your disc image.
  The game copies the files it needs to the "assets" folder next to the exe.
  Your image is only read, never changed.

Controls (from the original game)
  Up / Down arrow       jump forward / backward
  Left / Right arrow    move left / right
  Arrow + X or Space    jump left / right
  Z                     move / jump farther
  Esc                   options banner (rules, new game, save, load, exit)
  F11                   the game's "boss key"
  Keypad + / - / *      volume (Shift = effects, Ctrl = music), mute

  Alt+Enter             fullscreen on/off (added by the port)

Settings: hippohop.ini next to the exe (window size, fullscreen, smooth scaling, volume).
If the game crashes it writes hippohop_crash.log next to the exe - please send that file.

TinyCC (libtcc.dll) is licensed under the LGPL 2.1: see TinyCC-NOTICE.txt.
