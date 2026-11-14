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
- [ ] **The firestorm overlay fill** is about 10 cycles a pixel over the
  whole screen; two overlapping fills a frame could be merged when nothing
  is drawn between them.

- [ ] **A 0.6-second pause at every launch.** obj_time's Create loads the
  game's text into a ds_map: 1098 ds_map_add calls at about 20 us each
  (string duplication, TLSF allocation, stb_ds rehashing as it grows).
  Reserving the map's size up front, or interning the keys, should cut most
  of it.
- [ ] **Battle frames run at 34-35 ms**, just over the 33 ms budget: raster
  about 12 ms, present 6-9 ms, step and audio about 7 ms each.

## Tests

- Six device tests in `tests/`, run with `scripts/devtest.sh run tests`:
  the opening, the firestorm, Toriel's house, the Snowdin forest (Sans, then
  Papyrus), and two battles with speech bubbles (groups 11 and 12).
