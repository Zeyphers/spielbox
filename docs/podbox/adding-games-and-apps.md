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
   `{ title, cover_id, art, art_w, art_h, launch, cover_draw }`.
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
   than a few MB means calling `audio_stop()` first.
7. **The player's files** go in a folder of their own: `/<NAME>/` for game
   data the user supplies (`/DOOM/`), `/.rockbox/<name>/` for data the
   firmware owns (`/.rockbox/wiki/`). Never commit the user's game data.
8. **Controls**: wheel for the continuous axis (scroll, turn, aim), Select
   for the main action, Menu for back, Play for the second action, << and >>
   for paging or the sideways axis. Say them in a footer the first time.
9. **Simulator harness**, kept permanently, behind `#ifdef SIMULATOR`: an
   environment variable that opens the screen straight away and saves
   screenshots with `test_save_screen()` (`ROCKBOX_WIKI=<query>`,
   `ROCKBOX_AUTO_DOOM`), plus its name added to the two `getenv` lists in
   `root_menu_setup_screens()` so the sim boots into the Games menu. The
   menu itself: `ROCKBOX_AUTO_GAMES=1 ROCKBOX_GAMES_ROW=<cover_id>` saves a
   screenshot with that row selected. The SDL window cannot be driven by
   desktop control, so this is how a change is checked.

## A console game

The disc or ROM goes on the player, never in git: `/Games/PS1/`,
`/Games/N64/` or `/Games/PSP/`, its cover beside it in `covers/`. The menu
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
