# Undertale on PodBox: to do

## Readability

- [x] **Mid-fight enemy speech bubbles are hard to read.** Bubble text is
  now drawn twice as tall where the whole message fits the bubble, and one
  and a half times where only that fits (tests 05 and 06 show both).
- [ ] **Bubbles with four or more lines** still use the small size: there is
  no vertical room for taller text. A mini font one pixel wider would read
  better, but the letters already use their 4.5-pixel advance; it would need
  a tighter design (letters 4 wide with no gap where the next one is narrow).
- [ ] **The game's own font at 2x height loses its horizontal strokes**:
  text is point-sampled, so at half width and full height a 1-texel bar can
  fall between samples. Coverage sampling for text (as sprites already have)
  would fix it and would let other fonts than fnt_plain use the taller
  bubbles too.

## Speed

- [ ] **Vorbis decoding is about 15% of the CPU in every room.** Toriel's
  house plays two songs at once for its crossfade. Moving libtremor's hot
  code and tables into the codec IRAM (free while the game runs) would cut
  its cache misses, but needs a linker-script change outside `apps-ipod/`.
- [ ] **The collision box's float path** (about 1000 ARM926 instructions,
  360 boxes a frame in the firestorm). Integer products where the scales are
  whole numbers would remove four software multiplies per box.
- [x] **The firestorm overlay fills**: three stacked full-screen fills are
  now one pass (about 35 ms to 1 ms per drawn frame at the storm's peak).
- [ ] **Bullet sprites cost about 135 us each** at the firestorm's peak (was
  160: floorf now works on the float's bits, and the scale check is kept).
  Timed per sprite on the player: about 32 us routing to the pixel loop
  (three matrix transforms, four ceilf and the fixed-point conversions,
  all software float), 8 us of corner maths, about 55 us of pixels for
  some 350 pixels, and about 30 us that is really the merged darkening
  fill, applied by the first sprite drawn after it. Doing the axis route in
  fixed point is the next step; it has to stay bit-identical.
- [ ] **Game logic for 370 bullets was 21-23 ms a frame**, what held the
  storm's peak at about 9 of 30 frames drawn. The soft-float work per
  bullet is now mostly gone (QEMU instruction counts): motion 943 to 296
  (the near-integer snap and the zero tests from the bits), the
  outside-room box 949 to 581 plus its compares, and no locals frame (a
  TLSF malloc and free) for the native fire and end steps. Not yet timed
  on the player; the drawn count at the peak is the number to check.
  Still left per bullet: the four adds of the box, the image_index add,
  and the runner's dispatch of the two native steps.
- [ ] **Read "drawn", not "work mean".** The game keeps 30 steps a second by
  skipping the drawing of late frames, so the mean frame time includes cheap
  undrawn frames. The stats line's "drawn n/30" is what the player sees.
- [x] **Rooms with many tiles** (Snowdin's forest has 1203) walked every
  tile each frame to reach the cached runs, and copied the runs even on
  frames that are not shown. Sans's dialogue went from 15 to 24 frames
  drawn of 30, Papyrus's from 15 to 23, walking the forest from 28 to 30.
- [ ] **Sans's and Papyrus's scenes still draw about 24 of 30.** Per frame:
  the room's views 14 ms (raster about 5, instances' Draw events about 4),
  step 6.5, audio 5.7, present 2. The rest of the views time is not yet
  accounted for.
- [ ] **Measure with few timer reads.** USEC_TIMER is a peripheral read; a
  timer pair around each of 1200 tiles made the tiles look twice as costly
  as they were. Time whole stretches and subtract.
- [ ] **The rest of the launch**: about 2.5 s parsing game.ios and 1.2 s to
  the first room.
- [ ] **Battle frames run at 34-35 ms**, just over the 33 ms budget: raster
  about 12 ms, present 6-9 ms, step and audio about 7 ms each.

## Tests

- Seven device tests in `tests/`, run with `scripts/devtest.sh run tests`:
  the opening, the firestorm, Toriel's house, the Snowdin forest (Sans, then
  Papyrus), two battles with speech bubbles (groups 11 and 12), and a walk
  along room_ruins2. Any button or Hold stops a batch, so leave the player
  alone until it is back on the Mac.
