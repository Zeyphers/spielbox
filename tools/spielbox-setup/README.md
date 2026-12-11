# Spielbox setup app

The setup app installs Spielbox, puts Undertale, videos, Wikipedia, games and
ROMs on the iPod, and backs up or restores saves.
Download it from the [latest release](https://github.com/Zeyphers/spielbox/releases/latest) (`spielbox-setup-macos.zip`, `spielbox-setup-windows.exe` or `spielbox-setup-linux`), plug the iPod in, then open it:

- **macOS** (universal Apple Silicon + Intel, macOS 11+): unzip `spielbox-setup-macos.zip` and open **Spielbox Setup**. If macOS warns that it cannot verify the developer, right-click the app and choose **Open** (or allow it under **System Settings > Privacy & Security > Open Anyway**).
- **Windows** (64-bit): run `spielbox-setup-windows.exe`.
- **Linux** (64-bit x86): run `chmod +x spielbox-setup-linux && ./spielbox-setup-linux`. It needs WebKitGTK 4.1 and libusb, which most desktops already have (`sudo apt install libwebkit2gtk-4.1-0 libusb-1.0-0` if not).

The window shows whether it has found the iPod. If it hasn't, wait for the
iPod to appear as a drive. If it still doesn't, choose **Help Me Connect It**
when the app asks: it walks you through putting the iPod in disk mode. The
app asks before it changes anything on the iPod, and shows you which buttons
to hold when the iPod needs to be in a special mode.

Running it again is safe: files already on the iPod are skipped, your music
is never touched, and your settings and saves change only when you restore a
backup.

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

## Putting Wikipedia on the iPod

Choose **Download Wikipedia** to pick a language (English, Simple English,
Spanish, French, German, Portuguese, Italian, Japanese, Chinese, or any Kiwix
language code) and an edition — from **Top articles — summaries only** (around
280 MB) up to **All articles — full text + pictures** (over 100 GB) — or
choose a `.zim` file you already downloaded from
[download.kiwix.org/zim/wikipedia](https://download.kiwix.org/zim/wikipedia/).

The app converts it into a pack in `/.rockbox/wiki/` and deletes any
temporary `.zim` it downloaded afterwards. On the first run it offers to
download the three Python packages the converter needs (about 40 MB, using
your computer's Python 3) and keeps them for next time. When it's done, eject
the iPod, open **Games** and choose **Wikipedia**.

## Adding games and ROMs

Choose DOOM WADs, emulator ROMs or folders of them. The app sorts each file
into the folder the iPod reads and skips anything already there:

| File types | Folder on the iPod |
|---|---|
| `.wad` | `/DOOM` |
| `.gb` `.gbc` `.sgb` | `/Games/GB` |
| `.tap` `.tzx` `.z80` `.sna` | `/Games/ZX` |
| `.ch8` | `/Games/Chip8` |
| `.z64` `.n64` `.v64` | `/N64` |

## Backing up or restoring saves

**Back Up** copies your Undertale, DOOM, PodCraft and Game Boy saves, the
Games options and your iPod's settings into a dated folder under `Spielbox
Backups` in your `Documents` folder. **Restore a Backup** lets you choose
one of those folders and copies it back, backing up whatever is on the iPod
first.

## From a terminal

The app also runs without its window, which is handy for scripts:

```bash
./spielbox-setup-linux install
./spielbox-setup-linux videos ~/Movies/clip.mp4 ~/Movies/Shows
./spielbox-setup-linux wikipedia ~/Downloads/wikipedia_en_top_maxi.zim
./spielbox-setup-linux games ~/Games/doom1.wad ~/Games/ROMs
./spielbox-setup-linux backup
./spielbox-setup-linux restore
./spielbox-setup-linux /path/to/Undertale /media/you/IPOD
```

Set `SPIELBOX_VERBOSE=1` to see every step of the Undertale copy, and
`SPIELBOX_TERMINAL=1` to use the terminal even with no arguments. To build
the app from source, run `make` in this folder
(on Linux this needs `libwebkit2gtk-4.1-dev`).

