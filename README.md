# Spielbox

Spielbox is firmware for the iPod Classic and iPod Video with a games
carousel on the home screen: Undertale, DOOM, a block-building game,
Rockbox's own games, four emulators, a remake of the iPod's Parachute, a
video player and an offline Wikipedia.

It is a fork of [PodBox](https://github.com/anthonyfletcher/podbox) by Anthony
Fletcher, which is itself built on RockPod and [Rockbox](https://www.rockbox.org).
Everything PodBox does, Spielbox still does: colours that follow the music,
album and artist art everywhere, instant search, the playlist engine, the
playback report, Spike, the music quiz, car and dock support. Those are
PodBox's work, described in [PodBox's own README](docs/podbox/podbox-readme.md).
This page covers what Spielbox adds.

| iPod | Generation | Spielbox |
|---|---|---|
| **iPod Classic** | 6th / 7th gen (2007–2014) | Everything, Undertale at full speed |
| **iPod Video** | 5th / 5.5th gen (2005–2006) | Everything; Undertale and DOOM run slower; Undertale needs the 60/80 GB model's 64 MB |

Nothing else. For a Nano, Mini, Shuffle or Touch you want
[Rockbox](https://www.rockbox.org) itself.

---

# What Spielbox adds

## The Games carousel

**Games** on the home screen opens a cover-flow carousel with one cover per
game. Turn the wheel to pick one and press **Play** to start it, or
**Select** for its menu, which pops up over the covers: Play, plus the game's
own options where it has any. Emulator ROMs show up as covers of their own,
named from the file with release tags such as `(USA) [!]` stripped.

**Hold Menu and Select together for a second to leave any game.**

Undertale, DOOM and PodCraft stop your music while they run: they need the
memory the music buffer was using.

## Undertale

The whole of Undertale, played on the click wheel. It runs the real game's
code through [Cinnamon](https://github.com/Project-Sunshine-Native/cinnamon),
an open-source GameMaker runner, with a software renderer written for the
iPod's 320x240 screen, which happens to be Undertale's own resolution. On an
iPod Classic most rooms hold a steady 30 frames a second; during the busiest
final-boss attacks about one frame in five is skipped.

**You need your own copy of Undertale** (Steam or GOG, PC or Mac, version
1.08). Spielbox ships none of the game. The setup app copies it onto the
iPod for you; see [The setup app](#the-setup-app).

| Button | Undertale |
|---|---|
| Menu / Play / Previous / Next | up / down / left / right |
| Select | confirm (Z) |
| Wheel back | cancel (X) |
| Wheel forward, or the Hold switch | menu (C) |
| Select + Previous / Next | volume down / up (hold to repeat) |
| Menu + Select, held | quit to the Games list |

Saves go to `/Undertale/save/` on the iPod and survive updates.

## DOOM

id Software's original DOOM source, built for the iPod, with sound effects and
the OPL music. Put a WAD in `/DOOM` on the iPod: `doom1.wad` (the free
shareware episode), or your own `doom.wad`, `doomu.wad`, `doom2.wad`,
`plutonia.wad` or `tnt.wad`.

## PodCraft

A block-building game designed around one thumb on a click wheel. Turn the
wheel to look around, and tap Play first to tilt the view up and down. Menu
walks; hold it, or tap it to keep walking with your thumb free to steer.
Select places a block on a tap and mines on a hold. Previous and Next change
the hotbar slot on a tap and step sideways on a hold. Walking into a step
climbs it, so there is no jump button; Select with nothing in reach jumps.

## Rockbox's games

Ten of Rockbox's classic plugin games, back as built-in games with covers of
their own: Rockblox, Brickmania, Jewels, Solitaire, Sudoku, Minesweeper, 2048,
Chessbox, Space Rocks and SuperDom.

## Emulators

| System | Put files in | File types |
|---|---|---|
| Game Boy / Game Boy Color | `/Games/GB` | `.gb` `.gbc` `.sgb` |
| ZX Spectrum | `/Games/ZX` | `.tap` `.tzx` `.z80` `.sna` |
| Chip-8 | `/Games/Chip8` | `.ch8` |
| Pac-Man (arcade) | `/Games/PacMan` | the arcade ROM set |

Each file becomes its own cover in the carousel. The Game Boy emulator runs at
full speed on an iPod Classic, drawing every other frame so the sound never
breaks up. Bring your own ROMs.

## Parachute

A remake of the iPod's Parachute with hand-drawn sprites, at 30 frames a
second. Turn the wheel to aim the turret and press Select to fire.

## N64

The firmware has an N64 section that lists ROMs you put in `/N64` (`.z64`,
`.n64` or `.v64`). Playing one needs an engine built from that game, and the
setup step that builds Super Mario 64 from your own ROM is not released yet.
Until then a ROM is listed but does not start.

## Video

A **Video** row on the home screen lists the `.mpg` files in `/Video`, with
thumbnails and a filter as you type. The player has three aspect modes (Fit,
Fill and Stretch) and remembers where you stopped. Videos need to be MPEG-1
or MPEG-2. [The setup app](#the-setup-app) converts any video and puts it in
`/Video`; to do it by hand, [ffmpeg](https://ffmpeg.org) does it in one
command:

```bash
ffmpeg -i input.mp4 -vf scale=320:240:force_original_aspect_ratio=decrease:force_divisible_by=2 -fpsmax 30 -c:v mpeg2video -b:v 1000k -c:a mp2 -b:a 192k -f mpeg output.mpg
```

## Wikipedia

An offline Wikipedia on the iPod. Search titles as you type on the wheel, or
open a random article; articles have their pictures and a contents list, and
music keeps playing while you read. It reads packs made from a [Kiwix](https://kiwix.org) `.zim`
download with [`tools/wiki_pack`](tools/wiki_pack/wiki_pack.py), on your
computer:

```bash
pip install libzim lxml Pillow
python tools/wiki_pack/wiki_pack.py wikipedia_en_all_maxi.zim wikipedia
```

Copy the `wikipedia` folder it writes to `/.rockbox/wiki/` on the iPod. Pick
a smaller `.zim` (a "top articles" or "mini" edition) if your iPod is short
of space.

## Smaller changes

- **Tear-free drawing on the iPod Classic.** Games can wait for the LCD's
  own refresh before drawing, so a moving picture is not torn across the
  middle. Undertale uses it.
- **Sound starts cleanly in games and video.** The audio chip is powered up
  before a game or a video plays its first sound.
- **The iPod says Spielbox** to your computer over USB, to docks and to cars.

---

# Installing Spielbox

The easiest way is [the setup app](#the-setup-app): plug in the iPod and
choose **Install or update Spielbox**. It works out which iPod you have,
downloads the right zip, puts it on the iPod and, the first time, installs
the Rockbox bootloader too.

To do it by hand, download the zip for your iPod from the
[latest release](https://github.com/Zeyphers/spielbox/releases/latest):
`spielbox-ipod6g.zip` for the Classic, `spielbox-ipodvideo.zip` for the
Video. Unzip it onto the root of the iPod's disk, so the `.rockbox` folder
sits next to your music. That is the whole install, and the whole update.

> **First time with Rockbox on this iPod?** By hand, it also needs the
> Rockbox bootloader, installed once with
> [Rockbox Utility](https://www.rockbox.org/wiki/RockboxUtility): on its
> Installation tab tick only **Bootloader**, since installing Rockbox itself
> would replace Spielbox. The setup app does this for you. If you already run
> Rockbox, RockPod or PodBox, unzipping is all you need. Your settings, music
> database and saves are kept.
>
> The iPod must be formatted for Windows (FAT32). An iPod first set up on a
> Mac is not; restore it with iTunes on a Windows PC first, which erases it.

The first boot builds your music and art database in the background, so the
menus are slower for a while. **System > Background Tasks** shows how far it
has got. For setting up your library, art, lyrics, themes and the playlist
engine, see [PodBox's README](docs/podbox/podbox-readme.md); all of it applies
to Spielbox.

# The setup app

The setup app installs Spielbox and puts Undertale and videos on the iPod.
Plug the iPod into your computer, then open the app.

1. Download the setup app for your computer from the
   [latest release](https://github.com/Zeyphers/spielbox/releases/latest):
   - **Mac:** `spielbox-setup-macos.zip`. Open it, then right-click
     **Spielbox Setup**, choose **Open**, then **Open** again. macOS asks the
     first time because the app is not signed.
   - **Windows:** `spielbox-setup-windows.exe`. If SmartScreen warns you,
     choose **More info**, then **Run anyway**.
   - **Linux:** `spielbox-setup-linux`. Run `chmod +x spielbox-setup-linux`,
     then `./spielbox-setup-linux`. It needs WebKitGTK 4.1 and libusb, which
     most desktops already have
     (`sudo apt install libwebkit2gtk-4.1-0 libusb-1.0-0` if not).
2. The window shows whether it has found the iPod. If it hasn't, plug the
   iPod in and wait for it to appear as a drive. If it still doesn't, choose
   **Help Me Connect It** when the app asks: it walks you through putting the
   iPod in disk mode.
3. Choose what to do. The app asks before it changes anything on the iPod,
   says what it is doing at each step, and shows you which buttons to hold
   when the iPod needs to be in a special mode.

Running it again is safe: files already on the iPod are skipped, and your
music, settings and saves are never touched.

## Installing or updating Spielbox

The app reads which iPod you have from the Spielbox or Rockbox already on
it, or asks you (an iPod Classic has a metal front, an iPod Video a white or
black plastic one). It downloads the newest Spielbox for that iPod from the
[latest release](https://github.com/Zeyphers/spielbox/releases/latest) and
copies it on. Afterwards eject the iPod and unplug it; if it asks to
restart, choose Yes.

If the iPod still runs Apple's software, the app then installs the Rockbox
bootloader, which is what makes the iPod start Spielbox. It uses Rockbox's
own bootloaders and the same installer code as Rockbox Utility, so you don't
need Rockbox Utility. Your computer may ask for your password.

- **iPod Video:** nothing else to do. Unplug the iPod when the app says so.
- **iPod Classic:** the app asks you to put the iPod into recovery mode:
  with it plugged in, hold **Menu** and the center button for about 14
  seconds, until the screen goes black. The app finds it, the iPod beeps
  twice and restarts into Spielbox. If your computer offers to restore the
  iPod, choose **Cancel**. On Windows this needs Apple's iPod driver, which
  comes with iTunes or the Apple Devices app.

If you stop before the bootloader is on, choosing **Install or update
Spielbox** again goes straight back to this step. To start Apple's software
later, hold **Menu** while the iPod turns on.

## Putting Undertale on the iPod

The app finds Undertale in your Steam library (or GOG on Windows). If it
can't, it asks you to choose the folder Undertale is installed in. Then it:

1. copies the game (about 150 MB) to the iPod,
2. builds the texture cache (126 MB) the iPod needs, which takes a minute
   or two,
3. downloads cover art for Undertale and DOOM from their Steam store pages
   into `/Games/covers/`, for the Games menu. A cover you have put there
   yourself is kept. Without an internet connection this step is skipped,
   and each game shows a picture from its own files instead.

| On the iPod | What |
|---|---|
| `/Undertale/game.ios` or `data.win` | the game |
| `/Undertale/*.ogg` | its music |
| `/Undertale/cache/` | the game's pictures, converted for the iPod |
| `/Undertale/save/` | your saves, made when you first save |

When it's done, eject the iPod, open **Games** and choose **Undertale**. It
needs the PC or Mac release of Undertale; console and Xbox Game Pass copies
are a different build and will not run.

## Putting videos on the iPod

Choose the videos (or folders of them) in the window that opens. Any format
works: the app converts each one to fit the iPod's screen and saves it in
`/Video`. A video already on the iPod is skipped.

The conversion uses [ffmpeg](https://ffmpeg.org), a free video converter. If
your computer doesn't have it, the app offers to download it (about 35 MB on
a Mac or Linux, 120 MB on Windows) and keeps it for next time. When it's
done, eject the iPod and choose **Video** on its home screen.

## From a terminal

The app also runs without its window, which is handy for scripts:

```bash
./spielbox-setup-linux install
./spielbox-setup-linux videos ~/Movies/clip.mp4 ~/Movies/Shows
./spielbox-setup-linux /path/to/Undertale /media/you/IPOD
```

Set `SPIELBOX_VERBOSE=1` to see every step of the Undertale copy, and
`SPIELBOX_TERMINAL=1` to use the terminal even with no arguments. To build
the app from source, run `make` in [`tools/spielbox-setup`](tools/spielbox-setup)
(on Linux this needs `libwebkit2gtk-4.1-dev`).

---

# Playtesters

Spielbox gets better when someone plays it on a real iPod and says what
happened. If you do, [open an issue](https://github.com/Zeyphers/spielbox/issues)
and tell us:

- your iPod (Classic 80/120/160 GB, Video 30/60/80 GB) and the Spielbox release
- what you played and for how long
- anything that stuttered, looked wrong, sounded wrong or crashed, and where
  (an Undertale room or boss, a DOOM level, a ROM)
- the name you'd like to be credited under, if you'd like to be

Playtesters who ask to be credited are listed here, in the order they first
reported.

| Playtester | iPod | Tested |
|---|---|---|
| *Your name here* | | |

---

# Credits

- **[PodBox](https://github.com/anthonyfletcher/podbox)** by Anthony Fletcher:
  the firmware Spielbox is built on, and nearly everything outside the Games
  carousel.
- **RockPod** by Nux Li, where PodBox began.
- **[Rockbox](https://www.rockbox.org)**, and two decades of work by hundreds
  of contributors, including the authors of every game and emulator in
  *Rockbox's games* above.
- **[Cinnamon](https://github.com/Project-Sunshine-Native/cinnamon)** by
  Project Sunshine, the GameMaker runner Undertale plays on, itself a fork of
  [Butterscotch](https://github.com/MrPowerGamerBR/Butterscotch).
- **DOOM** by id Software, from its GPL source release.
- **Spun** by Siebe Majoor, behind PodBox's playback report.
- **Undertale** is by Toby Fox. Spielbox is not affiliated with him, with
  id Software or with Apple, and contains none of their games' data.

# Licence

Spielbox is free software under the GNU General Public License, version 2;
see [`docs/COPYING`](docs/COPYING). Cinnamon is under the Mozilla Public
License 2.0, in [its own folder](apps-ipod/games/undertale/cinnamon/LICENSE).
Undertale, DOOM's WADs and any ROMs are not part of Spielbox: you provide
your own.
