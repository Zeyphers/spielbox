# Handoff: Undertale iPod fight performance (2026-11-12)

Fights on the iPod 6G felt slow and stuttered. Working tree
`podbox-undertale`, branch `undertale-games`. Device logs:
`.build/undertale/ipod-log-20261112d.txt` (before) and `-e.txt` (the
reverted full-page promotion, `7ecacc1`/`67fc03d`).

## What the logs actually show

- **Steady slowness.** During a fight the log reads `drawn 40/150`: one frame
  in four is shown, and game logic falls to about 23 fps. A shown frame spends
  about 43 ms in sprite raster for roughly 15 sprites and 50k pixels. The cost
  is `swDrawCoverage`: the 640x480 battle screen draws every sprite at half
  scale, and that path did four to six software divisions per pixel (the
  ARM926 has no divide instruction). Measured under
  `qemu-system-arm -icount`: 253 instructions per pixel before, 58 after.
  About 14k pixels a frame go through it (enemies, the four buttons, the box
  edges).
- **Hitches.** Ten or so frames per battle took 100-400 ms on a texture crop
  load. A crop read whole page rows (6 KB a row on a 2048-wide page) to keep
  one sprite, at about 8.5 MB/s. The 32-slot cap was never the cause: no log
  has a single `crop reuse` eviction, so `bbd2222` (96 slots) changed nothing,
  though it is harmless and kept.
- Frame 374 (total 130, draw 17) is `room load 97 ms`, the battle room load.

## The fix (commit after `c93d30c`)

- `swDrawCoverage`: a shown texel needs no division, `swCoverTexels` needs
  none for up to three taps, and the averaging case does one. Output is
  bit-identical (an exhaustive host test covered every reachable value, and
  every frame of the battle, encounter, vanish, group-4 and ruins2 runs
  matches with coverage on).
- Texture cache **version 2**: each plane is stored in 64-texel vertical
  strips, so a crop reads only its own columns. In the real encounter, 41
  crops read 1.9 MB instead of 9.2 MB; the mid-fight crops drop from about
  40-100 ms to 1-7 ms each. Version 1 files are still read, so an iPod with
  the old cache keeps working, just without the crop gain.

## To get the crop gain on the iPod

Rebuild the cache on the Mac and copy it over (126 MB). The prebuild rewrites
pages already in the cache in the new layout:

```sh
cd .build/undertale/host && make
UT_HOST_POOL_MB=48 UNDERTALE_PREBUILD_CACHE=1 ./out/undertale-host <game dir> 1
cp <game dir>/cache/txtr-*.bin /Volumes/IPOD/Undertale/cache/
```

## Testing

`UNDERTALE_POINT_HALF=1 ./check.sh` passes. Plain `./check.sh` fails on the
battle frames for the old binary as well: its battle references predate the
coverage sampling, so compare coverage-on runs binary against binary instead.

## Still open

- Expected per shown battle frame after the fix: step ~6 ms, audio ~6 ms,
  raster ~15-20 ms. Not measured on the iPod yet; `UT_FIGHT_LOG` is still on
  for that.
- The kill step is 17-20 ms at 183 instances (`UT_VAP_MAX_BLOCKS` 160 in
  `ut_fastpath.c`); the user wants the dust kept.
- The battle background crop (page 2, 609x236) is about 54 ms once at battle
  start; warming it during the transition would hide it.
