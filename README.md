# Kingpin: Life of Crime — native Linux

Builds a native Linux install of Kingpin from a copy of the game you already own: the GOG or Steam
version, or a copy installed from the CD. The CD itself will not do, because its files are packed
inside a Windows installer. The result runs as a native Linux program.

## Download

Download `kp-linux-native-<version>.tar.gz` and its `.sha256` from the latest release at
https://github.com/molycode/kingpin-linux/releases, then check and unpack it:

    sha256sum -c kp-linux-native-<version>.tar.gz.sha256
    tar xf kp-linux-native-<version>.tar.gz
    cd kp-linux-native-<version>

The repository holds the sources only; the release package adds the binaries the installer needs.

## Install

    ./install.sh

Finds your copy of the game, asks where to put the native one, and offers a menu entry. Give it
both paths instead to run unattended:

    ./install.sh <your-game-dir> <target-dir>

Before it starts it checks for the 32-bit runtime libraries, naming anything missing along with
the command for your package manager. To see that check on its own, without installing anything:

    ./install.sh --check

If it reads your display wrongly, `KP_RESOLUTION=WxH ./install.sh` overrides it.

Your existing install is only read, and stays exactly as it is. The target must be a new
directory, or an empty one.

It copies `main/`, installs a patched engine and renderer, installs the compatibility shim,
matches the video mode and field of view to your display, and ends with a self-test that starts
the engine and checks the renderer.

Only `main/` comes across. If you have mod directories beside it, copy the ones you want
yourself.

## Playing

    <target-dir>/run-game.sh

Or from the applications menu.

The first run is a 1920x1080 window, or your display's own size if that is smaller. If your
display's native resolution is different, it is added to the video mode list.

The video mode and field of view are patched in at install time, so the install fits the display
it was made on. On a different monitor, run the installer again.

**Savegames do not carry over.** Kingpin ties a save to the exact game library that wrote it, and
this install has its own, so a save made on Windows will not load — the game stops with
*"Savegame was written by a different build of the game library"*. Your `main/save` folder is
copied across untouched, so nothing is lost on the Windows side; start a new game here.

## Settings

Anything with a menu entry is yours to set in Options, and it sticks.

The few things Kingpin has no menu for get defaults in **`main/kplaunch.cfg`**, which is created
once and never overwritten — edit them there:

| | |
|---|---|
| `s_mixahead` | how far ahead the engine mixes audio, default 0.15. Lower is less delay, but below 0.15 the mixer starves during fast menu navigation |
| `m_yaw`, `m_pitch` | mouse scaling per axis, default 0.022 |
| `cl_maxfps` | frame rate cap, default 125 |

Four cannot go in that file — the sample rate is fixed before it is read, and the other three are
not game settings at all. Put them in front of the command:

| variable | |
|---|---|
| `KP_SNDSPEED=N` | sample rate, default 22050. Not 11025, which makes the engine restart sound in a loop |
| `KP_LATENCY_MS=N` | audio queue depth in ms, default 15 — raise it if the sound crackles |
| `KP_RAW_MOUSE=0` | read the mouse through your desktop's pointer acceleration, as the 1999 game did |
| `KP_VSYNC=1` | put vsync back. It is off so that file downloads from a server are not capped at your refresh rate |

    KP_LATENCY_MS=25 <target-dir>/run-game.sh

## What is in your install

Beside your `main/` folder:

| | |
|---|---|
| `run-game.sh` | the launcher — sets up sound and input, then starts the engine |
| `kingpin.x86` | the 1999 Linux engine, patched for your display |
| `ref_glx.so` | the 1999 OpenGL renderer, with four small fixes |
| `kp_compat.so` | the compatibility layer: sound, mouse, window handling, OpenGL |
| `kingpin.conf` | tells the engine where its renderer is — it will not start without this |
| `libGL.so` | a link to your system's 32-bit OpenGL |
| `kingpin.png` | the icon, if you took the menu entry |

Inside `main/`: **`gamei386.so`**, the game library, in place of the Windows `gamex86.dll`; and
**`kplaunch.cfg`**, the settings above. File names there are lowercased, because Linux tells
`Pak0.pak` and `pak0.pak` apart where Windows does not.

The menu entry itself, if you took one, is `~/.local/share/applications/kingpin-native.desktop`.

## Running a server

    ./install.sh --dedicated <your-game-dir> <target-dir>

A dedicated server needs no graphics: the engine loads no renderer and links only `libdl`,
`libm` and `libc`, so this installs the engine and the game library and nothing else — no
32-bit X11, OpenGL or PulseAudio. About 530 MB, almost all of it your game data. Start it
with:

    <target-dir>/run-server.sh +exec server.cfg

`main/server.cfg` is left as your copy of the game shipped it. One thing worth knowing: the
stock `setmaster master.ogn.org` no longer resolves; use `setmaster master.kingpin.info`.

The game library is server-side — a client joining your server never loads one — so players
connecting with a stock install are unaffected.

## Where it is tested

Ubuntu, Debian and Linux Mint. The prerequisite check is tested on fresh Ubuntu 22.04 and 24.04 and
Debian 12 and 13, and the game is played on Ubuntu 24.04 and Linux Mint 22. On Fedora, openSUSE and
Arch the check names the packages to install, but nothing has been tested there. Anything else is
best effort.

A virtual machine is not recommended. VirtualBox sizes the display to its window, and with mouse
integration on the mouse feels wrong; switch it off (Host+I) before starting the game.

If something goes wrong, run the game like this and include what it prints when you report it:

    KP_DEBUG=1 <target-dir>/run-game.sh

## Licence

[LICENSE](LICENSE) says who owns each part and on what terms. Our own work — the installer,
launchers, shim, patcher and tools — is MIT.

Kingpin: Life of Crime is © Xatrix Entertainment / Interplay. None of the game's data, maps,
models or sounds are redistributed here. `payload/` carries the freely-distributed 1999 Linux
engine and GL renderer unmodified, the game's 32x32 icon, our own build of the game library
from Xatrix's released SDK (see the kp-mod project), and the compatibility shim
(`kp_compat.so`). Patches are applied on your machine by `patches/kp-patch.py`, which checks
each original's hash first and documents every byte it changes.
