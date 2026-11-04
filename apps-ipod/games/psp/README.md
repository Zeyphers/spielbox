# PlayStation Portable games

A PSP disc image plays from the Games menu the same way the Nintendo 64 and
PlayStation 1 sections do: the game is **not** linked into the firmware. Its
code is recompiled into a position-independent blob that the firmware loads and
runs, and the blob talks to the player through one function-pointer table.

This page is the part a user or a future maintainer needs. The long-form notes
live beside the build, in `.build/psp/` (git-ignored, generated from the disc):
`BUILD.md`, `STATUS.md` and `PERFORMANCE.md`.

## What goes on the device

```
/PSP/                                disc images; the menu scans this
/PSP/covers/LocoRoco.jpg             optional 240x240 cover
/.rockbox/psp/locoro/engine.pspb     the recompiled engine, ~9 MB
```

A disc is matched to an engine by its `PARAM.SFO` disc id, not by filename, so
`Loco_Roco_USA.iso` and `LocoRoco.iso` are the same entry. Currently:

| disc id | title | engine |
| --- | --- | --- |
| `UCUS98662` | LocoRoco | `locoro` |

`.cso` is refused with a message; unpack it to `.iso` first. The reader only
needs ISO9660, and a compressed image would cost a decompressor in the firmware
for no gain.

## Controls

The mapping follows the N64 section, which is what the wheel and the four
buttons allow:

| iPod | PSP |
| --- | --- |
| wheel (thumb) | analogue stick, absolute direction |
| Select | Cross |
| Play | Circle |
| Prev | Square |
| Next tap | Triangle |
| Menu tap | Start |
| Menu hold 1.5 s | quit |

The four buttons on the wheel suspend the stick until the thumb lifts, so a
press does not also nudge it.

## How a game runs

```
psp.c        the Games-menu section: scan /PSP, read PARAM.SFO, launch
psp_iso.c    ISO9660 + PARAM.SFO + the boot module's header
psp_blob.c   load, relocate and verify a .pspb, start it on its own thread
psp_api.c    the tunables the table exposes: render size, frame pacing, scaling
psp_api.h    struct psp_host_api -- everything the blob can ask the player for
```

The blob format matches the N64 one: a header with a magic, an image size, a
BSS size, an entry offset, a relocation count and a CRC32, then the image,
then a list of 32-bit offsets that need the load address added.

Inside the blob is the recompiled game plus a small platform layer that supplies
what a PSP game expects from its firmware: threads, the GE display list, the
pad, the disc, and the file system. On a 216 MHz ARM9 with no FPU and no GPU,
the GE commands are rasterised in software and every float is soft-float.

## Building

Two halves, and they have separate toolchains.

**The engine blob** is built from the user's own disc, on a Mac or Linux host:

```
cd .build/psp
python3 build/build_engine.py          # decode, recompile, assemble the blob
cd host && ./build-host.sh             # platform + corpus -> engine.pspb
```

The recompiler, the asset tools and the platform layer are in `.build/psp/`
too, and `BUILD.md` there has the full sequence including the QEMU bench.
Nothing from the disc is ever committed: the ISO, the recompiled C and the
blob all stay under the git-ignored `.build/`.

**The firmware** is the normal Rockbox build for the iPod Classic:

```
../configure --target=ipod6g --appsdir=apps-ipod
make zip && ../bundle-theme.sh && ../bundle-help.sh && ../bundle-trim.sh
```

Then copy the firmware zip over `/Volumes/IPOD` (it does not overwrite
`config.cfg`) and copy the blob to `/.rockbox/psp/locoro/engine.pspb`. Back up
`/.rockbox/rockbox.ipod` before flashing.

## Testing

The bench runs the real blob on QEMU's ARM926 board with the clock tied to
instructions, so a frame rate means something:

```
cd .build/psp/bench
BLOB=../locoro/engine.pspb ./run.sh quit=200 shots=1
```

`-icount shift=3` models about 125 MIPS, close to the iPod once cache misses are
counted. Do not quote wall-clock frames per second from it: it measures the
host. The host prints `fps guest`, which is the modelled rate, and that is the
number the 15 FPS budget is written against.

## Status

Working: the Games menu section, the ISO reader, the blob loader (QEMU-tested),
recompilation of the whole boot module (14,338 functions), the platform layer,
and enough of the 2D rasteriser that menus draw in a fraction of a frame.

Not working yet: the boot reaches the "Sony Computer Entertainment America
Presents" plate and freezes before the title screen. Five of the six character
objects are missing because the archive sections holding them are never read
from the disc, and the teardown loop over the object list then walks into
module text. Audio (ATRAC3+, SAS), video (MPEG/PSMF) and text (libfont) have no
implementation, and the nine Sony codec `.prx` modules the game loads at boot
are refused rather than faked. No stage has loaded, so no gameplay frame has
been measured.

`STATUS.md` in `.build/psp/` has the full sequence, the measurements behind each
decision and the next three steps.
