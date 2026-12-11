<p align="center">
  <img src="docs/banner.png" alt="Spielbox: Undertale running on an iPod Classic">
</p>

<p align="center">
  <a href="https://github.com/Zeyphers/spielbox/releases/latest"><img src="https://img.shields.io/badge/download-latest%20release-2ea44f?style=for-the-badge" alt="Download the latest release"></a>
  <a href="https://www.youtube.com/watch?v=h5Y6hAM3iAQ"><img src="https://img.shields.io/badge/YouTube-showcase%20video-FF0000?style=for-the-badge&logo=youtube&logoColor=white" alt="Watch the showcase video on YouTube"></a>
  <img src="https://img.shields.io/badge/iPod-Classic%20%7C%20Video-555555?style=for-the-badge&logo=apple&logoColor=white" alt="For iPod Classic and iPod Video">
  <a href="docs/COPYING"><img src="https://img.shields.io/badge/licence-GPL--2.0-blue?style=for-the-badge" alt="GPL-2.0"></a>
</p>

Spielbox is firmware for the iPod Classic and iPod Video that adds a games
carousel to the home screen: **Undertale**, **DOOM**, a block-building game,
Rockbox's games, four emulators, Parachute, a video player and an offline
Wikipedia. Your music and everything the iPod already did stay as they are.

| Your iPod | Spielbox |
|---|---|
| **iPod Classic**, 6th / 7th gen (2007–2014) | Everything, Undertale at full speed |
| **iPod Video**, 5th / 5.5th gen (2005–2006) | **Untested on real hardware** — builds for it and should work; Undertale and DOOM will run slower, and Undertale needs the 60/80 GB model |
| Nano, Mini, Shuffle, Touch | Not supported: use [Rockbox](https://www.rockbox.org) |

> **Untested on 5G/5.5G hardware:** Everything so far has been tested on a real iPod Classic (6G/7G). The iPod Video (5G/5.5G) builds are tested in the simulator only — they should work, and reports from 5G owners are welcome.

# Install

1. **Download the setup app.** Get `spielbox-setup-macos.zip` (Mac),
   `spielbox-setup-windows.exe` (Windows), or `spielbox-setup-linux` (Linux)
   from the [latest release](https://github.com/Zeyphers/spielbox/releases/latest),
   plug your iPod in, and open it.
   - **iPod format:** the iPod must be formatted for Windows (FAT32). An iPod
     first set up on a Mac is HFS+, and has to be restored with iTunes on a
     Windows PC first, which erases it.
   - **macOS:** unzip `spielbox-setup-macos.zip` and open **Spielbox Setup**.
     If macOS warns that it cannot verify the developer, right-click the app
     and choose **Open** (or allow it in **System Settings > Privacy &
     Security > Open Anyway**).
   - **Linux:** run `chmod +x spielbox-setup-linux` first; it needs
     WebKitGTK 4.1 and libusb (`sudo apt install libwebkit2gtk-4.1-0
     libusb-1.0-0` on Debian/Ubuntu if missing).
2. **Install Spielbox and the bootloader.** Choose **Install or update
   Spielbox** in the app. It downloads the newest build for your iPod, copies
   it on, and installs the Rockbox bootloader if the iPod still runs Apple's
   software (no Rockbox Utility needed). Updating later is the same button and
   keeps your music, settings, and saves.
3. **Add Undertale, videos, Wikipedia, games, and ROMs.** Use the other rows in
   the setup app to copy and convert Undertale, convert videos, download and
   pack Wikipedia, sort DOOM WADs and emulator ROMs, or back up and restore
   saves. See the [setup app guide](tools/spielbox-setup/README.md) for all
   details and terminal usage.

<details>
<summary>Manual install (without the setup app, except Undertale)</summary>

1. **Install the Rockbox bootloader, once.** Skip this if your iPod already
   runs Rockbox, RockPod or PodBox. Open
   [Rockbox Utility](https://www.rockbox.org/wiki/RockboxUtility) and on its
   Installation tab tick only **Bootloader**: installing Rockbox itself would
   replace Spielbox.
2. **Copy Spielbox on.** Download `spielbox-ipod6g.zip` (Classic) or
   `spielbox-ipodvideo.zip` (Video) from the
   [latest release](https://github.com/Zeyphers/spielbox/releases/latest) and
   unzip it onto the root of the iPod, so the `.rockbox` folder sits next to
   your music. Updating is the same step. Your settings, music database and
   saves are kept.
3. **Add games.** DOOM wants a WAD in `/DOOM`, the emulators want ROMs in
   `/Games` ([where each goes](#emulators)), and videos go in `/Video`
   ([how to convert them](#video)). Undertale still needs the setup app to
   build its texture cache.

</details>

The first boot builds your music and art database in the background, so the
menus are slower for a while; **System > Background Tasks** shows how far it
has got.

**Hold Menu and Select together for a second to leave any game.**

---

# Showcase

<p align="center">
  <a href="https://www.youtube.com/watch?v=h5Y6hAM3iAQ">
    <img src="https://img.youtube.com/vi/h5Y6hAM3iAQ/maxresdefault.jpg" width="600" alt="Undertale on the iPod Classic with Spielbox — showcase video">
  </a>
  <br>
  <a href="https://www.youtube.com/watch?v=h5Y6hAM3iAQ">Watch the showcase video on YouTube</a>
</p>

---

# What's on it

## The Games carousel

**Games** on the home screen opens a cover-flow carousel with one cover per
game. Turn the wheel to pick one and press **Play** to start it, or
**Select** for its menu, which pops up over the covers: Play, plus the game's
own options where it has any. Emulator ROMs show up as covers of their own,
named from the file with release tags such as `(USA) [!]` stripped.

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
1.08). Spielbox ships none of the game. Putting it on the iPod uses the
[setup app](tools/spielbox-setup/README.md): the game's pictures have to be
converted on a computer first.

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

Super Mario 64 is the only N64 game so far. The hard part, porting the N64
engine to the iPod, is done, so more games may follow. Super Mario 64 runs
on the iPod Classic only.

Put your own ROM in `/N64` (`.z64`, `.n64` or `.v64`) and it appears in the
Games carousel. It also needs an engine built on a computer from that ROM,
and the tool that builds it is not out; until it is, the game is listed but
does not start.

## Video

A **Video** row on the home screen lists the `.mpg` files in `/Video`, with
thumbnails and a filter as you type. The player has three aspect modes (Fit,
Fill and Stretch) and remembers where you stopped. The
[setup app](tools/spielbox-setup/README.md) converts and copies videos for
you; videos need to be MPEG-1 or MPEG-2, and
[ffmpeg](https://ffmpeg.org) converts any video by hand in one command:

```bash
ffmpeg -i input.mp4 -vf scale=320:240:force_original_aspect_ratio=decrease:force_divisible_by=2 -fpsmax 30 -c:v mpeg2video -b:v 1000k -c:a mp2 -b:a 192k -f mpeg output.mpg
```

## Wikipedia

An offline Wikipedia on the iPod. Search titles as you type on the wheel, or
open a random article; articles have their pictures and a contents list, and
music keeps playing while you read. The
[setup app](tools/spielbox-setup/README.md) can download and convert
Wikipedia for you, or you can build a pack by hand from a
[Kiwix](https://kiwix.org) `.zim` download with
[`tools/wiki_pack`](tools/wiki_pack/wiki_pack.py):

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

# Music library

## Where to put your music

Copy music anywhere on the iPod drive outside `.rockbox` — for example `/Music/Artist/Album/01 Track.flac`. Music already synced by iTunes in `/iPod_Control/Music` is scanned too, as long as the files are not DRM-protected.

For album art and artist portraits to show in lists and carousels, organise folders by artist and album:

```text
Music/
└── Artist/
    ├── folder.jpg
    └── Album/
        ├── folder.jpg
        ├── 01 Track.flac
        └── 01 Track.lrc
```

- **Limit which folders are scanned:** by default Spielbox scans the whole drive (`/`). To scan only `/Music` (for instance, to keep game audio out), switch `Settings > Settings Mode` to `Everything` and set `Settings > Library > Database > Select Directories to Scan`.
- **Lyrics:** embed them in the audio file, or save a `.lrc`, `.lrc8` or `.snc` file beside the track with the same filename (`Select + Play` opens them on the Now Playing screen).
- **Audiobooks:** give them a genre of `audiobook`, `spoken word`, `book`, `podcast` or `podcasts` and turn on `Settings > Library > Music > Segregate Audiobooks` to move them into their own **Audiobooks** menu with automatic resume (and `Settings > Playback > Chapter Marks` for `.m4b` and `.mp3` chapters).

## Supported music formats

Spielbox reads standard and lossless audio formats directly — no converting or iTunes required:

- **Lossy:** MP3 (`.mp3`, `.mp2`, `.mpa`, `.mp1`), AAC (`.m4a`, `.m4b`, `.mp4`), Ogg Vorbis (`.ogg`, `.oga`), Opus (`.opus`), Speex (`.spx`), WMA (`.wma`, `.asf`), Musepack (`.mpc`), AC-3 (`.ac3`, `.a52`)
- **Lossless:** FLAC (`.flac`), ALAC (`.m4a`), WAV (`.wav`), AIFF (`.aif`, `.aiff`), WavPack (`.wv`), Monkey's Audio (`.ape`, `.mac`), Shorten (`.shn`)
- **Tracker / chiptune:** `.mod`, `.nsf`, `.nsfe`, `.spc`, `.sid`, `.sap`, `.adx`

DRM-protected files (such as old iTunes `.m4p` purchases) will not play.

## Artwork

- **Album covers:** save `folder.jpg` or `cover.jpg` inside the album folder (`Artist/Album/folder.jpg`). Without one, the cache only picks up embedded cover art as tracks are played.
- **Artist portraits:** save `folder.jpg` or `cover.jpg` inside the artist folder (`Artist/folder.jpg`).
- **Format:** baseline (non-progressive) JPEG, ideally around `300x300` px. Larger images take longer to resize into the cache.
- **Auto-fetching:** [`tools/art_fetch`](tools/art_fetch/README.md) can fetch and resize square baseline JPEGs for an `Artist/Album` library from your computer (`python tools/art_fetch/art_fetch.py both /path/to/Music`).

## Titles and sorting

Spielbox builds the Music browser from your files' metadata tags (Title, Artist, Album, Track Number, Year, Genre).

- **Trim Titles:** turn on `Settings > Library > Music > Trim Titles` to hide trailing tags such as `(feat. ...)`, `(Taylor's Version)`, `[Live]` or `- 2021 Remaster` on the Now Playing screen without modifying your files or database. Edit [`/.rockbox/trim.config`](apps-ipod/trim.config) (one pattern per line, `*` wildcard) and toggle the setting off and on to reload it.
- **Sorting:** `Settings > Library > Music > Sort Ignoring The/A/An` ignores leading articles when sorting artists and albums, and `Sort Albums By` changes album order.
- **Album year from folder names:** if tracks carry individual single dates, switch `Settings > Settings Mode` to `Everything`, turn on `Settings > Library > Database > Year From Folder Name` and name folders like `1998 - Album` (applies on the next database rebuild).

## Updating the database and art cache

- **Automatic:** `Scan on Eject` is on by default, so unplugging the iPod after copying new files scans for changes in the background. Check progress under **System > Background Tasks**.
- **Manual:** if a new album or cover does not appear, open **Settings > Library > Maintenance** and choose:
  - **Update Database** — scans for music added or changed since the last scan.
  - **Update Index** — refreshes the album and artist lists used by the carousels and charts.
  - **Update Art Cache** — generates thumbnails for newly added or replaced `folder.jpg` / `cover.jpg` files.
  - **Rebuild Database** / **Rebuild Art Cache** — discards everything and scans from scratch (slow on large libraries).

---

# Built on PodBox

Spielbox is a fork of [PodBox](https://github.com/anthonyfletcher/podbox) by
Anthony Fletcher, which is itself built on RockPod and
[Rockbox](https://www.rockbox.org). Everything PodBox does, Spielbox still
does: colours that follow the music, album and artist art everywhere, instant
search, the playlist engine, the playback report, Spike, the music quiz, car
and dock support. [PodBox's own README](docs/podbox/podbox-readme.md) covers
all of it, including setting up your library, art, lyrics and themes.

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
