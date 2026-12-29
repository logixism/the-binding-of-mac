# Repentance+ on a Mac

This builds a native Apple silicon app from the Windows game you own. It is the
game's own code, recompiled to arm64: no Windows, no Wine, no emulator, no
browser. Saves, achievements and online play go through the Steam client and
Epic Online Services, as on PC.

## What you need

- An Apple silicon Mac with macOS 13.3 or later.
- *The Binding of Isaac: Rebirth* with every DLC up to Repentance+, version
  **1.9.7.22**, installed by Steam in the usual place. Set `ISAAC_GAME_DIR` if
  it is elsewhere. The Windows files are what gets recompiled.
- Apple's command line tools (`xcode-select --install`), and
  [Homebrew](https://brew.sh)'s `cmake`, `ninja` and `node`
  (`brew install cmake ninja node`).
- About 5 GB of disk space.

## Build and play

```sh
python3 scripts/recomp/macos/build.py        # build
open output/recomp/macos/Isaac.app           # play; Steam has to be running
```

The first build downloads its tools, then analyses the game, which takes about
15 minutes. Later builds only redo what changed.

The build reads the installed game and never writes to it. Nothing made from the
game's files leaves `tools/`, `output/` and `.scratch/`, which git ignores. Do
not share the finished app: it contains the game's code.

## Saves

With Steam Cloud on, which is the game's default, your saves are the same ones
the PC version uses. Local files are in
`~/Library/Application Support/Binding of Isaac Repentance+`: `options.ini`,
`log.txt`, `save_backups`, and the saves themselves when Steam Cloud is off.

Before the first run it is worth copying your cloud saves, which are in
`~/Library/Application Support/Steam/userdata/<your id>/250900/remote`.

To look around without risk, start the game so that it can read your Steam
account but not change it. Progress, achievements and online play are off in
this mode:

```sh
ISAAC_STEAM_READONLY=1 ISAAC_SAVE_DIR=/tmp/isaac-test \
  output/recomp/macos/Isaac.app/Contents/MacOS/Isaac
```

## Achievements

They unlock on Steam as you play. If your save has some that Steam does not, the
achievements page in the game's Stats menu sends them all again.

As on PC, a save that has not got far yet earns nothing while a mod or the debug
console is on.

## Online

The game does not allow online play with mods on: turn them off in the **Mods**
menu and restart. Everyone needs the same game version.

## Mods

Workshop mods you are subscribed to, and mods in the game folder, load as they
do on PC. Turning one on or off is recorded in your own folder; the game folder
is left alone.

## Window

A pixel of the game is a pixel of the screen, so on a Retina display the window
opens small. Resize it or go full screen; the game remembers. `ISAAC_HIDPI=0`
opens it at the usual size, with a softer picture.

## When something goes wrong

Start the app from Terminal, as above but without `ISAAC_STEAM_READONLY=1` if you
want your real saves. A crash prints the instruction it happened at and the
functions that led there. The output contains your Steam ID: remove it before you
post it anywhere.

| Variable | |
| --- | --- |
| `ISAAC_STEAM_READONLY=1` | Read from Steam, never write |
| `ISAAC_STEAM=0` | Run as if Steam were not there |
| `ISAAC_EOS=0` | No online services |
| `ISAAC_EOS_TRACE=1` | Print online calls and their results |
| `ISAAC_SAVE_DIR=<folder>` | Keep local files somewhere else |
| `ISAAC_HEADLESS=1` | No window |
| `ISAAC_SHOT=<frame>:<file>,...` | Save the picture at a frame |
| `ISAAC_KEYS=<frame>:<key>,...` | Press keys at given frames |

`ISAAC_KEYS` does not know what is on the screen, and the file select screen has a
**Delete File** entry. Use it only with `ISAAC_STEAM_READONLY=1` and a separate
`ISAAC_SAVE_DIR`.

## When the game updates

The build stops with a message when the installed game is not the version it was
written for: addresses differ in each version. Until this tree supports the new
one, an app you already built also refuses to start, because it reads the
installed files. Supporting a new version means:

1. In `scripts/recomp/macos/build.py`: `VERSION`, `SECTION_SHA256`, `TIMESTAMP`,
   `ENTRY_RVA`, `IMAGE_SIZE` and the two addresses in `REPLACED`.
2. In `scripts/recomp/macos/include/isaac_native.h`: the executable's addresses.
3. In the `ISAAC_NATIVE` branches of `host_boot.c` (`ISAAC_TLS_TEMPLATE_VA`) and
   `host_shims_module.c` (`THR_*`): the thread start-up addresses.
4. `build.py`. It stops if a function the game points at was not recompiled, or
   if it does not know how many argument bytes a Windows function takes
   (`scripts/recomp/host/stdcall_bytes.tsv`).

## How it works

`build.py` lists its stages at the top. The recompiler is shared with the browser
version and described in [recomp-architecture.md](recomp-architecture.md). What is
particular to the Mac is in `scripts/recomp/macos/`:

| | |
| --- | --- |
| `include/isaac_native.h` | How the game's 32-bit addresses map into a 64-bit process |
| `src/mac_window.m`, `mac_gl.c`, `mac_gamepad.m` | Window, OpenGL, keyboard, mouse, controllers |
| `src/mac_fs.c`, `mac_audio.c`, `mac_curl.c` | Files and mods, sound, uploads |
| `src/mac_steam.cpp`, `mac_eos.c` | The Steam and Epic libraries |
| `src/mac_math.c`, `mac_printf.c`, `libm/` | Arithmetic and number formatting that match a PC's, which online play depends on |

The tests next to them in `tests/` do not start the game.
