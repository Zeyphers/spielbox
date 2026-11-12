# Handoff: Undertale iPod fight performance (2026-11-12)

## The problem

On the iPod 6G Rockbox port, fights in Undertale feel slow, and killing an
enemy stutters. The user wants the fight scene fast without losing effects.

The working tree is `~/spielbox/podbox-undertale`
(symlinked as `/tmp/podbox-ut`), branch `undertale-games`. Read `CLAUDE.md`
there and the workspace `AGENTS.md` before changing anything. Firmware work
stays in this repo; `podbox-ports` only carries the generated patch/bundle.

## Instrumentation that exists now

`apps-ipod/games/undertale/ut_engine.c` has:

```c
#define UT_FIGHT_LOG 1
```

When on, every frame whose room name contains `"battle"` writes two lines,
capped at 1800 frames per run:

```
FIGHT <frame> room_battle total <ms> step <ms> audio <ms> draw <ms> raster <ms> drawn <n> inst <n>
FIGHT draw fast <calls> (<px>) gen <calls> (<px>) alpha <px> opaque <px> scaled <px> crop <n> miss a/b/c/d/e
```

Every tenth frame also logs heap use, top VM events and step phases. Leave this
on until the work is done; it is cheap enough (the numbers below came from it).

Device log: `/Volumes/IPOD/Undertale/log.txt`. Copy it off the iPod before
analysing:

```sh
cp /Volumes/IPOD/Undertale/log.txt .build/undertale/ipod-log-<name>.txt
```

`FIGHT` frame numbers are global frame counters, not per-battle counters.

## What the logs showed

### Before any crop change: `.build/undertale/ipod-log-20261112d.txt`

778 battle frames, 70 over 50 ms, 9 over 100 ms. The spikes were **texture
crop loads**, not blending:

| frame | total | draw | raster | crops | notes |
| --- | --- | --- | --- | --- | --- |
| 379 | 410 ms | 385 | 382 | 9 | battle starts, 42k px |
| 462 | 150 ms | 134 | 131 | 2 | |
| 492 | 140 ms | 130 | 127 | 2 | |
| 467 | 120 ms | 112 | 110 | 1 | |
| 547 | 130 ms | 108 | 103 | 1 | |
| 850 | 110 ms | 89 | 72 | 2 | kill, 158 instances |

In the same run, frame 374 drew **193,229 pixels in 17 ms** with 332 draw
calls. Blending is cheap; each crop load costs roughly 40-100 ms of disk seek
and read. `crop 9` on frame 379 means nine such reads in one frame.

The kill step cost is a separate, smaller problem: step reaches 17-20 ms at
183 instances (18 base plus capped dust), and audio reaches 20-30 ms on
skipped frames.

### After the promotion attempt: `.build/undertale/ipod-log-20261112e.txt`

Commit `7ecacc1` promoted a page to a full load after three crops. Result:
crop thrash mostly disappeared (32 crops -> 5, 9 frames over 100 ms -> 2), but
the promotion itself read the 6 MB battle page in one draw:

```
[26.31] FIGHT 317 ... total 720 step 8 audio 2 draw 712 raster 709 ... crop 3
```

Average fight frame time was unchanged (~27 ms/frame). The full page is much
worse than the crop burst it replaced, so `7ecacc1` was reverted in `67fc03d`.
Do not reintroduce full-page promotion for pages this size.

The eviction log also shows the crops are tiny: 0-20 KB each, not megabytes.
So the 32-slot cap, not the memory budget, was cycling them.

## Current state

- `bbd2222` "Undertale: keep 96 texture crops per page" raises
  `SW_PAGE_CROPS` from 32 to 96 in `sw_renderer.c`. Rationale: the battle
  needs more than 32 regions; 96 slots cost little because crops are small.
- The exact host check passed with this change:
  `cd .build/undertale/host && UNDERTALE_POINT_HALF=1 ./check.sh` -> `CHECK PASSED`.
- The hardware build was started and then stopped by the user before it
  finished. **No 96-slot firmware has been installed or measured on device.**
- The iPod currently has `7ecac17fc-261112`, which is the reverted promotion
  build (the 720 ms one). The user should not judge the 96-slot idea from it.
- `podbox-ports` is at `8e284ca`, firmware bundle/patch through `bbd2222`.
- Last device log copied: `.build/undertale/ipod-log-20261112e.txt`
  (contains the old run and the promotion run).

## Next steps

1. Finish and test the 96-slot build:

   ```sh
   cd /tmp/podbox-ut
   PATH=~/rockbox-toolchain/bin:$PATH ./build-hw.sh
   ```

2. Install without wiping settings:

   ```sh
   unzip -o -q build-hw-ipod6g/rockbox.zip -d /Volumes/IPOD
   diskutil eject /Volumes/IPOD
   ```

   Keep `.rockbox/config.cfg`; do not delete `.rockbox`.

3. Have the user fight and kill one enemy, then copy the new `FIGHT` lines and
   compare with `ipod-log-20261112d.txt`. Expected with 96 slots: the initial
   burst of about 9 crops once per battle, no repeated 1-2 crop spikes in later
   frames. If that holds, the 100-400 ms draw stalls should collapse to the one
   initial load.

4. If the initial battle load still stutters, the next lever is to warm the
   battle page's crops during the room transition instead of on the first
   combat frame. Do not solve it by loading the whole page.

5. After draw stalls are gone, look at the kill step: 17-20 ms at 183
   instances. Options are a native particle Step path or a lower
   `UT_VAP_MAX_BLOCKS` in `ut_fastpath.c` (currently 160); the user rejected
   removing dust entirely before, so keep some.

6. There is also an unexplained ~110 ms in frame 317 of the promotion run
   (total 130, step 3, audio 0, draw 17). Check present/vsync before assuming
   it is rendering.

## Commits, newest first

- `bbd2222` 96 texture crops per page (current, host-checked, not installed)
- `67fc03d` revert full-page promotion
- `7ecacc1` full-page promotion (measured 720 ms, do not use)
- `6f07efd` per-frame fight logging
- `521f9fa` dust block quota 160
- `f14df6d` death dust cap attempt

Port bundle: `podbox-ports` `8e284ca` (patch/bundle through `bbd2222`).
