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
  The decoder's hot files are now copies in `tremor_shim/` that give the
  same PCM to the bit. mus_house1 decodes in about 166 ARM926 instructions
  a frame, half of them the FFT and the IMDCT's rotations. Still to try:
  decoding codebook entries straight into the residue add
  (`decode_packed_block` and `vorbis_book_decodevv_add`, 12%, each call
  setting up its own bit cache); `ldm`/`stm` pairs in the window
  overlap-add (`ut_block.c`, 8%); and the divisions, three quarters of
  which come from `floor1_inverse1`'s `render_point` and
  `vorbis_book_decodevv_add`'s chunk sizes.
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
  fill, applied by the first sprite drawn after it. The axis route is now
  fixed point for whole-texel sprites under a power-of-two view scale
  (99% of the firestorm's sprite draws): about 1000 ARM926
  instructions instead of 2500, bit-identical. Since then, ARM926
  instructions per bullet: the pixels (a 15x16 masked 1:1 copy, not a
  blend) 3530 to 1980, the corner maths 889 to 471. Not re-timed on the
  player; the pixels' share there is likely more memory than
  instructions, as each row reads a new texture line.
- [x] **A packed copy of each bullet frame does not pay on the player.**
  The bullet page's rows are 2048 bytes apart, so a cache model gives a
  15x16 frame 25-31 line misses a draw, and a packed copy of its shown
  texels gives none for 140 more instructions a bullet. On the iPod the
  packed copy makes the firestorm's raster 0.3-0.5 ms a frame slower and
  its peak 13.5 drawn of 30 instead of 14.0: those misses cost less than
  the model says. Leave it out (the patch is in podbox-ports,
  `undertale/perf-tools/packed-bullet-frames.diff`).
- [x] **The battle's grid background** (611x238 alpha, drawn at half size
  every frame, 98% clear): drawn from each row's runs of shown texels,
  366,000 to 51,000 ARM926 instructions a draw, and 2670 to 817 source
  lines read.
- [ ] **Game logic for 370 bullets**: on the player the storm's step went
  from 21.4 to 15.5 ms a frame at its peak once the per-bullet soft-float
  work went (motion 943 to 296 ARM926 instructions a bullet, the
  outside-room box 949 to 581, no locals frame for the native steps), but
  the peak still draws about 8 of 30: drawing the bullets is now the
  larger cost. The runner's dispatch of the two native steps is now one VM
  setup per run of instances (330 to 169 instructions per instance per
  event), and the box's offsets are kept on the sprite: the whole step is
  1750 to 1115 instructions a bullet, native bodies aside, not yet timed on
  the player. What is left is the float arithmetic itself (eight adds and
  two multiplies a bullet) and the profiled call per instance.
- [ ] **Draw time outside the rasteriser**: at the firestorm's peak the
  player shows 14.3 ms of draw a frame, 7.5 of it raster and 2.0 the two
  Draw events, so about 4.8 ms is the runner's own work. Done, in ARM926
  instructions a drawn frame: the drawable list's sort, which runs in
  Runner_drawPre every frame bullets are made or destroyed, 82k to 28k
  (natural merge, not qsort); the frame index of each sprite draw without
  a divide, 42 to 20 a draw. Not done, each found in the host harness:
  the Draw GUI, GUI End, Pre and Post passes each walk all 370 drawables
  for one handler (about 40k; the event table's bySlot list could give a
  bitmap of the objects to look at); four projection setups a frame, two
  soft-float 4x4 multiplies each (about 30k; the inputs repeat, so the
  result could be kept); and the per-bullet dispatch through
  Renderer_drawSelf. Together these are under 2 ms by instruction count,
  so cache misses on the 370 instances, read once per pass, are a likely
  part of the rest; QEMU does not show them. Not yet timed on the player.
- [ ] **The firestorm's step at its peak, profiled whole** (the real engine
  object on QEMU arm926, firestorm frames 60-90, about 300 bullets: some
  416k instructions a step; the player's phase times are about 30 times
  these counts in k-instructions, phase for phase). Where it goes:
  normal 28% (interpreted Steps, then the fire Step: its heart pre-check,
  dispatch and two timer reads per call), alarm 20% (firestormgen's
  interpreted Alarm and the bullets' first trig, plus fixed per-frame
  work: the 256-key keyboard loop, the any-key scan and the mouse's room
  position in software float), async 12% (it is the outside-room test:
  the box call and its four adds per bullet), motion 11%, end 10%, begin
  9% (obj_time's interpreted begin Step; the bullets have no handlers
  there), cleanup 4% (any destroyed instance sweeps every object's two
  lists; sweeping only the destroyed instances' objects and ancestors
  would remove it), pre 3.5%. Next, cheapest first: that cleanup sweep;
  timing each native run once instead of each call (two slow timer reads
  per bullet per event on the player); the trig cache key compared as
  bits; the outside-room test as precomputed per-sprite x and y limits
  (float addition is monotonic, so each edge test is one compare).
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

- [x] **The snow-floor room (room_tundra_snowpuzz)** walking past the
  floor (device test 08) draws 30 of 30, up from 10: obj_snowfloor's Draw
  runs natively, pushes included, collision_circle is skipped for patches
  the player is nowhere near, and patches that cannot reach the screen
  draw nothing.
- [ ] **Pushing through the snow floor draws 15-29 of 30** (device test
  09, frames 120-210; 30 of 30 before the player reaches the dots). A
  drawn frame there is about 37 ms against 33: the snow floor's Draw
  14-17 ms, the rest of the drawing ~5.5, the step ~7, present ~5. Each
  float compare, subtract or multiply is a library call of about 0.5 us
  on the iPod (GMLReal is a float). Of the snow floor's time, rebuilding
  the pushed dots' circles is ~4.5 ms (~170 us each, half corners and
  half triangles), the draw_circle calls ~3 (~8 us each; most of it the
  circle table's lookup, which touches a 1.7 KB entry per way),
  collision_circle ~1.4, camera moves ~1.7, pushing ~1.

## Tests

- Nine device tests in `tests/`, run with `scripts/devtest.sh run tests`:
  the opening, the firestorm, Toriel's house, the Snowdin forest (Sans, then
  Papyrus), two battles with speech bubbles (groups 11 and 12), a walk
  along room_ruins2, and the snow-floor room walked past (08) and across
  (09). Any button or Hold stops a batch, so leave the player
  alone until it is back on the Mac.
