# Adding a game or an app

For whoever is adding one. This is an internals document: it names source
files and assumes the tree is open. Read the workspace's `CLAUDE.md` (one
level above this checkout) first for where things live and how they are
backed up.

## Where the work happens

`main` is the player's firmware: what `scripts/flash.sh` puts on the iPod.
Every game or app is built on its own branch, in its own checkout beside the
others, and merged into `main` when it works:

```sh
cd "<workspace>/podbox-main"
git worktree add -b <name>-games ../podbox-<name> main
```

Build from the `Rockpod_Software` symlink, never from `Rockpod Software`
(`tools/configure` refuses a path with a space), with the ARM toolchain on
`PATH`:

```sh
export PATH=~/rockbox-toolchain/bin:$PATH
cd ~/spielbox/podbox-<name>
./build-sim.sh            # simulator, build-sim-ipod6g/rockboxui
./build-hw.sh ipod6g      # iPod Classic, build-hw-ipod6g/rockbox.zip
./build-hw.sh 5g          # iPod Video
```

Finished: merge the branch into `main` from the `podbox-main` checkout, build
both players there, flash, and back up:

```sh
git merge <name>-games
./build-hw.sh ipod6g && ./build-hw.sh 5g
scripts/flash.sh          # the iPod must be mounted
scripts/backup.sh
```

## Which kind is it

| It is | It goes | Example |
| --- | --- | --- |
| A game or app whose source compiles for the player | a row in **Games > Native** | PodCraft, DOOM, Undertale, Wikipedia |
| One of upstream Rockbox's plugin games | a Native row, through `games/rockbox/rbport` | Rockblox, Solitaire, Chessbox |
| A ROM for an emulator PodBox has | its console's folder on the player | Game Boy, ZX Spectrum, Chip-8 |
| A PS1, N64 or PSP disc or ROM | its console's folder on the player; the menu finds it | Silent Hill, Super Mario 64, LocoRoco |
| A screen used often enough to deserve the home screen | a **home-screen row** | Video |

Apps go in Games > Native like games do. A home-screen row costs a root
menu code, an activity, a language string and a theme icon, so it is for
things used daily.

## A Native game or app

1. **Code** in `apps-ipod/games/<name>/` (a game) or `apps-ipod/screens/<name>/`
   (an app). Import an upstream engine unchanged as its own first commit,
   naming the upstream URL and commit. Add every `.c` to `apps-ipod/SOURCES`.
   There are no plugins: everything links into the core.
2. **Entry point**: `int <name>_screen(void)`, returning `GO_TO_PREVIOUS`
   when the player leaves, or `GO_TO_ROOT` after USB was plugged in. Never
   `exit()`. A second launch in the same boot must work.
3. **The row**: one line in `native_games[]` in `apps-ipod/games/games_menu.c`:
   `{ title, cover_id, art, art_w, art_h, launch, cover_draw, opts }`.
   Select on its cover opens the game's panel (cover, Play, and Options when
   `opts` lists any); PLAY on the cover starts it at once.
4. **Cover**, 128x128 with no title on it (the menu prints that below), the first of these that exists is shown:
   - a JPEG on the card, `/Games/covers/<cover_id>.jpg` (or
     `/.rockbox/games/covers/`). To ship one, put it in
     `apps-ipod/games/covers/<cover_id>.jpg`: `bundle-covers.sh` adds it to
     the zip. Prefer this to a built-in bitmap, which is held in RAM from
     boot (32 KB a cover);
   - `cover_draw(x, y, size)`, drawing it from the game's own data
     (DOOM's title screen);
   - a built-in bitmap: a 24-bit BMP in `apps-ipod/bitmaps/native/`, listed in
     `apps-ipod/bitmaps/native/SOURCES` and `apps-ipod/bitmaps/bitmaps.make`
     (`BMPHFILES`), included as `bitmaps/<name>.h`, with
     `BMPWIDTH_<name>, BMPHEIGHT_<name>` as `art_w, art_h`.
5. **Screen**: draw on the bare LCD with the theme off and put it back on the
   way out (`custom_screen()` in `screens/wiki/wiki.c`); push an activity
   (`ACTIVITY_PLUGIN` will do) so the status bar and sleep behave.
6. **Memory**: one `core_alloc()` allocation, pinned while the screen is up
   and freed on the way out. Size it for the 32 MB iPod Video. Taking more
   than a few MB means calling `audio_stop()` first. Everything static -- the
   code, every global array, a built-in bitmap -- is in the firmware image
   and held in RAM from boot whether the game runs or not, so a large array
   is a pointer filled at launch instead. `arm-elf-eabi-nm --size-sort -S`
   on the `.o` files of `build-hw-ipodvideo` lists the big ones.
7. **The player's files** go in a folder of their own: `/<NAME>/` for game
   data the user supplies (`/DOOM/`), `/.rockbox/<name>/` for data the
   firmware owns (`/.rockbox/wiki/`). Never commit the user's game data.
8. **Controls**: wheel for the continuous axis (scroll, turn, aim), Select
   for the main action, Menu for back, Play for the second action, << and >>
   for paging or the sideways axis. Say them in a footer the first time.
   Menu and Select held for a second leaves any game: where the game reads
   the buttons, `if (game_quit_requested())` leaves its own clean way,
   saving what it would save on a normal quit (`games/game_quit.h`; DOOM's
   `read_button()` is the shortest example).
9. **Simulator harness**, kept permanently, behind `#ifdef SIMULATOR`: an
   environment variable that opens the screen straight away and saves
   screenshots with `test_save_screen()` (`ROCKBOX_WIKI=<query>`,
   `ROCKBOX_AUTO_DOOM`), plus its name added to the two `getenv` lists in
   `root_menu_setup_screens()` so the sim boots into the Games menu. The
   SDL window cannot be driven by desktop control, so this is how a change
   is checked. The Games screen takes a script of its own, which reaches any
   game through the menu with no harness code at all:

   ```sh
   ROCKBOX_AUTO_GAMES=1 VIDEO_SHOTS=/tmp/shots \
     VIDEO_KEYS="100:scroll+1,120:scroll+1,200:play,350:select" \
     VIDEO_SHOT_TICKS="300,500" VIDEO_RUN=520 ./rockboxui
   ```

   Ticks are 1/100 s from the Games screen opening; each `scroll+1` is one
   slide, and the native rows come in `native_games[]` order. Scripted
   presses are queue events, which `button_status()` never sees: a game that
   reads held buttons gets nothing from them, and `GAME_QUIT_AFTER=<ticks>`
   stands in for the quit chord. The sim's incremental `make` does not see a
   change to `games/rockbox/rbport.h`: delete the games' objects first.

## A Rockbox plugin game

Upstream's plugins are still in the tree, unbuilt, under `apps/plugins/`.
One becomes a Native row this way (Rockblox is the worked example):

1. **Import it unchanged** into `apps-ipod/games/rockbox/` as its own commit,
   with the `lib/` files it includes (into `games/rockbox/lib/`) and the
   bitmaps upstream picks for 320x240 (preprocess
   `apps/plugins/bitmaps/native/SOURCES` with `LCD_WIDTH=320`,
   `LCD_HEIGHT=240`, `LCD_DEPTH=16`, `HAVE_LCD_COLOR`).
2. **Port it** with the sed the first ten used (in the commit that ported
   them): `*rb->current_tick` to `current_tick`, `rb->global_settings->` to
   `global_settings.`, `rb->screens[X]` to `(&screens[X])`, then every other
   `rb->` removed, `plugin.h` to `games/rockbox/rbport.h`. Rename
   `plugin_start` to `<name>_plugin_start` and add a `GAME()` line to
   `rockbox_games.c`. Then check by hand, because each of these compiled
   and was wrong:
   - a local variable named like a core global (`current_tick`) that the
     sed turned into a copy of itself;
   - forwarding macros (`#define open(a, ...) rb->open(...)`) that now
     bypass the firmware's own `open`;
   - `#undef read` / `#undef write`, which were there for the plugin API;
   - a global named like a core one (`settings`, `highscores`): the link
     fails with `-fno-common`, and `static` or a rename fixes it;
   - function `static`s and globals a plugin got fresh on every load but
     the core keeps between launches (ZXBox's allocator offset).
3. **Emulators and engines with clashing globals** are sealed instead:
   listed in `games/rockbox/emulators.make`, partial-linked with only
   `<name>_plugin_start` left global. A console is a folder entry in
   `games/rockbox/roms.c` plus a `CONSOLE_*` section in `games_menu.c`.

`rbport.c` gives every port `exit()`, `plugin_get_buffer()`,
`plugin_get_audio_buffer()` and `rbport_calloc()`, and quits it when the
chord is held: its button, action and menu calls are wrapped (an emulator
handles the chord in its own Quit, so its saves are written).

## A console game

The disc or ROM goes on the player, never in git: `/Games/PS1/`,
`/Games/N64/`, `/Games/PSP/`, `/Games/GB/`, `/Games/ZX/` or `/Games/Chip8/`,
its cover beside it in `covers/` (for a ROM, named like the ROM file
without its extension; libretro's thumbnail collection is named the same
way). The menu
scans those folders. A new engine for an existing console lives in
`podbox-ports/<console>/` with its glue in `apps-ipod/games/<console>/`; a new
console is a new `CONSOLE_*` section in `games_menu.c`, with count, name,
cover and launch functions like `ps1.c`'s.

## A home-screen row

Copy Video's shape, commit by commit (`git show 92edc11df0` on `main`):

- `GO_TO_<NAME>` in `apps-ipod/root_menu.h`, a `<name>_scrn` function and its
  `items[]` slot in `apps-ipod/root_menu.c`, a `MENUITEM_RETURNVALUE`, a
  name in the root-order table and its place in the default menu list;
- `ACTIVITY_<NAME>` in `apps-ipod/system/activity.h`;
- `LANG_<NAME>` in `apps-ipod/lang/english.lang`;
- the row's icon: a glyph in `themes/scrim/.rockbox/fonts/24x24-icons.fnt`
  (edit it with `tools/convfnt`) and a `%Sx(<Name>),<glyph>,` pair in
  **both** `scrim.sbs` and `scrim_p.sbs`;
- the start-screen rule in `root_menu_setup_screens()`, so the player never
  wakes up inside it.

## Before merging into main

- `./build-sim.sh`, `./build-hw.sh ipod6g` and `./build-hw.sh 5g` all clean.
- The harness screenshots show it running, and the Games list shows its row
  and cover.
- Engine work that lives in `.build/` is copied into `podbox-ports/<name>/`
  with a `README.md`: where the player's files go, the controls, the branch.
- Say plainly what was not tried on a real iPod.

## What not to add

A copy of a specific existing game -- its name, look, levels or exact
mechanics -- even renamed; build an original in its genre instead. And
nothing that needs a game's copy protection broken: Apple's click-wheel
games are encrypted for Apple's firmware, and PodBox does not decrypt
them.
