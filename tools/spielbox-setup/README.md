> **Not released yet.** This is the guide for when the setup app ships.

# Spielbox setup app

The setup app installs Spielbox and puts Undertale and videos on the iPod.
Download it from the [latest release](https://github.com/Zeyphers/spielbox/releases/latest) (`spielbox-setup-macos.zip`, `spielbox-setup-windows.exe` or `spielbox-setup-linux`), plug the iPod in, then open it.

The window shows whether it has found the iPod. If it hasn't, wait for the
iPod to appear as a drive. If it still doesn't, choose **Help Me Connect It**
when the app asks: it walks you through putting the iPod in disk mode. The
app asks before it changes anything on the iPod, and shows you which buttons
to hold when the iPod needs to be in a special mode. On Linux it needs
WebKitGTK 4.1 and libusb, which most desktops already have
(`sudo apt install libwebkit2gtk-4.1-0 libusb-1.0-0` if not).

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
the app from source, run `make` in this folder
(on Linux this needs `libwebkit2gtk-4.1-dev`).

