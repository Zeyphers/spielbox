# Undertale on PodBox: to do

## Readability

- [ ] **Mid-fight enemy speech bubbles are hard to read.** The bubbles beside
  an enemy (Froggit, Toriel, Papyrus in battle) use a small font and rarely
  fill the bubble, so there is room for heavier text. Try a bolder version
  first: either a second font made from the current one with each glyph
  drawn one pixel wider, or the renderer drawing that font twice, one pixel
  apart. Keep the glyph advance unchanged so line breaks and bubble sizes
  stay as the game laid them out. Check the result against a screenshot of
  each kind of bubble before and after.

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

## Tests

- Four device tests in `tests/`, run with `scripts/devtest.sh run tests`:
  the opening, the firestorm, Toriel's house, and the Snowdin forest (Sans,
  then Papyrus).
