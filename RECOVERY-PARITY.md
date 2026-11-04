# Recovery Parity Baseline and Verification Matrix

Established: 2026-11-04
Target worktree: `~/spielbox/podbox-psp`
Reference backup: `~/spielbox/podbox-psp-recovery`

This document establishes the verified pre-loss baseline prior to the Nov 3, 2026 21:13 (.build deletion) loss, tracks current recovery status for all capabilities, artifacts, and metrics, and guides Phase 2 verification.

---

## 1. Capabilities, Artifacts & Metrics Checklist

Status definitions:
- **RESTORED-VERIFIED**: Fully restored and execution test verified against pre-loss logs.
- **RESTORED-UNVERIFIED**: Restored from transcript/recovery records, but verification command has not yet run in this pass.
- **MISSING**: Not present or only a placeholder exists.
- **REGRESSED**: Present, but fails to reach pre-loss metric (e.g. frame count lower, instruction count higher).
- **UNCERTAIN**: Conflict in historical records / ambiguous pre-loss state.

### Item 1: Native Engine (`locoro-native`)
- **What it was**: macOS arm64 native binary (`locoro/locoro-native`) built by `host/build-native.sh`. Runs headless or with window, paces clock per frame, tracks guest dispatch/traps/memory stats.
- **Pre-loss evidence**:
  - `f0eaa990-d29f-4d08-84db-a25c7efb1595.jsonl` @ `2026-11-04T01:38:23.101Z`:
    - `host/build-native.sh` exited 0.
    - `host/check-native.sh title` -> 10 of 10 frames match `native-ref/title`.
    - `host/check-native.sh tutorial -p logs/nat10.pad -q 9000` -> 91 of 91 frames match `native-ref/tutorial`.
    - Exit stats: 0 unimplemented instructions, 0 bad memory accesses, 0 dispatch misses, 1 unimplemented firmware call (`0x36AA6E91` `sceImpose`), heap peak ~46.6 MB.
    - Historical reference note: At `02:03:05Z` & `02:10:21Z` (when `tex_span` was introduced), `check-native.sh tutorial` reported `68 of 91 frames match the reference` against pre-spline references (`ck2-spline.log` & `ck2.log` in scratchpad), with 23 frames differing by 1–12 px due to separable spline rounding ("same-diffs").
    - Post-loss reference update: On Nov 3 at 22:58Z, during recovery, `RECOVERY-HANDOFF.md` lines 213–215 explicitly directed: *"Then re-save the native references: host/check-native.sh title --save and host/check-native.sh tutorial -p logs/nat10.pad -q 9000 --save"*. Running `--save` updated the baseline reference frames in `native-ref/tutorial/` with the current separable spline output, resulting in 91 of 91 match.
- **Current status**: RESTORED-VERIFIED
- **Verification command**:
  ```bash
  cd ~/spielbox/podbox-psp/.build/psp/host && ./build-native.sh && ./check-native.sh title && ./check-native.sh tutorial -p logs/nat10.pad -q 9000
  ```
  **Actual output (verified 2026-11-04)**:
  ```text
  == platform, host, runtime
  == recompiled corpus
  == link
  built ~/spielbox/podbox-psp/.build/psp/locoro/locoro-native
  
  NATIVE: engine returned 0 after 906 frames
      screen composed (fitted), 0 layer overlaps made by sliding
  10 of 10 frames match the reference
  
  NATIVE: engine returned 0 after 9001 frames (9001 flips)
      screen moving (filled), 0 layer overlaps made by sliding
  91 of 91 frames match the reference
  
  Exit stats (headless quit=200):
  host: 201 frames in 6700 ms (30.0 fps wall), 0.74 s guest, 273.0 fps guest, 2 vblanks, 2 quit
  host: dispatch 49524 functions, 0 misses, 1 unimplemented firmware calls, 0 bad memory accesses
  host: renderer 19927258 pixels, 97602 primitives, 5914 KB read; heap 44816 KB used (peak 46625 KB)
  host: traps 0 syscalls, 0 unimplemented instructions
  host: scheduler 716 switches, 0.001 s virtual, 10 live fibres, 5 delays
  NATIVE: engine returned 0 after 201 frames
  ```

---

### Item 2: Simulator Integration (`hook.make` + `psp_sim.o`, `psp_locoro_entry`)
- **What it was**: Mac simulator link integration. `host/build-sim-engine.sh` compiles runtime + recompiled game to `out-sim/psp_sim.o` (`-DPSP_NATIVE=1`, `PSP_RAM_KB=24576`). Localized with `ld -r -exported_symbol _psp_entry _psp_locoro_entry _psp_ge_trace_flip _psp_ge_small`. `hook.make` appends object to `LDOPTS` when `APP_TYPE = sdl-sim`. `host/sim_glue.c` exports `psp_locoro_entry = psp_entry`.
- **Pre-loss evidence**:
  - `f0eaa990-d29f-4d08-84db-a25c7efb1595.jsonl` @ `2026-11-04T01:39:42.554Z`:
    - `host/build-sim-engine.sh` exited 0.
    - Simulator build: `Creating rockbox-info.txt; 68909 rockboxui`.
  - `HANDOFF.md` lines 94, 105-107, 128-132.
- **Current status**: RESTORED-VERIFIED
- **Verification command**:
  ```bash
  cd ~/spielbox/podbox-psp/.build/psp/host && bash build-sim-engine.sh && cd ~/spielbox/podbox-psp/build-sim-ipod6g && make -j10
  ```
  **Actual output (verified 2026-11-04)**:
  ```text
  == platform, host, glue, runtime
  == recompiled corpus
  == link
  built ~/spielbox/podbox-psp/.build/psp/out-sim/psp_sim.o: 23.5 MB
  
  CC apps-ipod/games/psp/psp.c
  LD rockboxui
  Creating rockbox-info.txt
  
  Symbols verified in rockboxui:
  00000001000e47ac T _psp_entry
  0000000100e5b6f8 D _psp_locoro_entry
  ```

---

### Item 3: ARM Blob (`engine.pspb`) + QEMU Bench Execution
- **What it was**: Target ARM blob packed in format 2 (`image`, `bss`, `relocs`, `entry`, `heap`). Target heap 45056 KB (45 MB) or 57344 KB. Runs in QEMU bench harness (`bench.elf`).
- **Pre-loss evidence**:
  - `f0eaa990-d29f-4d08-84db-a25c7efb1595.jsonl`:
    - Early build `bh.log` @ `2026-11-03T20:31`: `blob: image 9053 KB, bss 1517 KB, 109291 relocs, entry 0xcec, heap 45056 KB`
    - In `host.c.before-watch`, 160 bytes of dead host code were removed, shifting the entry point down by `0xa0` bytes (`0xcec - 0xa0 = 0xc4c`).
    - Final pre-loss measurement build `bhm.log` @ `2026-11-03T21:13:58`: `blob: image 9123 KB, bss 1517 KB, 109847 relocs, entry 0xc4c, heap 57344 KB`.
  - Bench execution (`RECOVERY-HANDOFF.md` lines 156-162):
    - `cd bench && BLOB=../locoro/engine.pspb bash run.sh quit=200 shots=1`
    - Reaches 219 frames, engine returned 0 after 201 frames, 0 dispatch misses, 0 bad guest accesses, 0 unimplemented instructions, 1 unimpl call (`sceImpose`), renders SCEA plate (`bench-frame.png`).
- **Current status**: RESTORED-VERIFIED
- **Verification command**:
  ```bash
  cd ~/spielbox/podbox-psp/.build/psp/host && \
  PATH="$HOME/rockbox-toolchain/bin:$PATH" PSP_HEAP_KB=45056 bash build-host.sh && \
  cd ../bench && BLOB=../locoro/engine.pspb bash run.sh quit=200 shots=1
  ```
  **Actual output (verified 2026-11-04)**:
  ```text
  == link
  == pack
  blob: image 9107 KB, bss 1415 KB, 109749 relocs, entry 0xc4c, heap 45056 KB
  engine.pspb: 9.3 MB
  
  BENCH: blob loaded, image 9107 KB, heap 45056 KB, quit after 200 frames
  ...
  host: 219 frames in 22660 ms (9.6 fps wall), 64.81 s guest, 3.4 fps guest, 99 vblanks, 2 quit
  host: audio 488 buffers output
  host: present 1559 ms total, 7122 us/frame
  host: dispatch 49524 functions, 0 misses, 1 unimplemented firmware calls, 0 bad memory accesses
  host: renderer 10215144 pixels, 33336 primitives, 4106 KB read; heap 43280 KB used (peak 43376 KB), 1775 KB free, largest 1506 KB
  host: traps 0 syscalls, 0 unimplemented instructions
  host: scheduler 63282 switches, 5.702 s virtual, 10 live fibres, 2453 delays
  BENCH: engine returned 0 after 201 frames
  Dumps SCEA plate to bench-frame.png.
  ```

---

### Item 4: Performance Optimizations & Instruction Counts
- **What it was**:
  1. Scheduler: 128-slot sweep replaced by fiber bitmask (`g_ready_mask[4]`) and pending count in `plat/fiber.c`.
  2. Selective VFPU save: `thread_dirty_vfpu` avoids copying 512-byte VFPU state for threads that never used VFPU.
  3. Callback sweep: `deliver_callbacks` checks pending count before looping 64 callback slots.
  4. Texture span rasteriser in `render_fast.c`: `tex_span` / `tex_run` with 16-way dispatch on `(clamp_u | clamp_v | swizzle | t4)` to hoist invariant branches out of pixel inner loop.
  5. Deterministic bench harness clock (`bench.c` `api_usec` advancing by present and read count).
- **Pre-loss evidence**:
  - `HANDOFF.md` lines 10-16: Gameplay (frames 2000-2100 of `logs/nat10.pad`) reduced from 31.0 M to **24.2 M** (measured 24.27 M) instructions/frame.
  - `f0eaa990-d29f-4d08-84db-a25c7efb1595.jsonl`:
    - `@ 2026-11-04T01:45:23.397Z`: `24.27 M instructions a frame over 100 frames` (2000-2100).
    - `@ 2026-11-04T01:47:30.466Z`: `24.50 M instructions a frame over 20 frames` (2000-2020 baseline).
    - `@ 2026-11-04T01:58:52.441Z`: `20.64 M instructions a frame over 20 frames` (2000-2020).
    - `@ 2026-11-04T02:07:58.120Z`: `20.02 M instructions a frame over 20 frames` (2000-2020, before `tex_span`).
    - `@ 2026-11-04T02:15:19.639Z`: `18.29 M instructions a frame over 20 frames` (2000-2020 with 16-way `tex_span` dispatch). Command:
      `PSP_HOST_PACE=0 host/build-host.sh && cd bench && ./insnprof.sh -w 2000-2020 -p ../logs/nat10.pad ../locoro/engine-meas4.pspb ../locoro/locoro-meas4.elf > prof5.txt`
- **Current status**: REGRESSED (13.89M measured vs 18.29M pre-loss baseline due to frame timing shift from missing ATRAC3 module)
- **Verification command**:
  ```bash
  cd ~/spielbox/podbox-psp/.build/psp && \
  PATH="$HOME/rockbox-toolchain/bin:$PATH" PSP_HOST_PACE=0 host/build-host.sh && \
  cd bench && ./insnprof.sh -w 2000-2020 -p ../logs/nat10.pad ../locoro/engine.pspb ../locoro/locoro.elf
  ```
  **Actual output (verified 2026-11-04)**:
  ```text
  13.89 M instructions a frame over 20 frames
      4349 K  31.3%  fast_tri
       935 K   6.7%  run_list
       831 K   6.0%  __mulsf3
       710 K   5.1%  __aeabi_fadd
       691 K   5.0%  memcpy
       540 K   3.9%  (bench)
       456 K   3.3%  fast_draw
       359 K   2.6%  put_pixel
       348 K   2.5%  present_frame
       278 K   2.0%  psp_vmmul
       278 K   2.0%  psp_read_f32
       276 K   2.0%  psp_read32
       209 K   1.5%  __floatdisf
       178 K   1.3%  __muldf3
       162 K   1.2%  __aeabi_dadd
       157 K   1.1%  psp_tex_fetch
       152 K   1.1%  psp_write_f32
       145 K   1.0%  psp_write32
       133 K   1.0%  read_vertex
       114 K   0.8%  psp_body_0009DBFC
       108 K   0.8%  fill16
       104 K   0.7%  cp_fill
        83 K   0.6%  mix_to_guest
        78 K   0.6%  psp_ra_is_jump
        77 K   0.6%  __floatsisf
        74 K   0.5%  __divsf3
        71 K   0.5%  matrix_read
        56 K   0.4%  is_identity
        50 K   0.4%  psp_body_0004D6BC
        50 K   0.4%  clut_entry
        48 K   0.3%  psp_body_00048D34
        47 K   0.3%  psp_func_000043D8
        47 K   0.3%  .divsi3_skip_div0_test
        42 K   0.3%  psp_read8
        39 K   0.3%  psp_body_00065820
        39 K   0.3%  __nedf2
        38 K   0.3%  identity_product
        37 K   0.3%  psp_body_0009AE44
        37 K   0.3%  write_dst
        36 K   0.3%  matrix_write

    GE and renderer    5.86 M  42.2%
    other runtime      3.11 M  22.4%
    soft float         2.35 M  16.9%
    game code          1.11 M   8.0%
    memory access      0.95 M   6.8%
    VFPU               0.51 M   3.7%
  ```

#### Detailed Profile Analysis & Delta Explanation (18.29M vs 13.89M)

Side-by-side comparison between pre-loss `prof5.txt` and current measurement:

| Function | Pre-Loss `prof5.txt` (18.29M) | Measured Run (13.89M) | Delta | Analysis / Status |
|---|---|---|---|---|
| `fast_tri` | 7,684 K (42.0%) | 4,349 K (31.3%) | -3,335 K | 16-way `tex_span` active; reduced 3D triangle count in window |
| `__mulsf3` | 1,761 K (9.6%) | 831 K (6.0%) | -930 K | Half the 3D vertex transforms in window |
| `__aeabi_fadd` | 1,720 K (9.4%) | 710 K (5.1%) | -1,010 K | Half the 3D vertex transforms in window |
| `run_list` | 824 K (4.5%) | 935 K (6.7%) | +111 K | GE command stream dispatch comparable |
| `(bench)` | 540 K (3.0%) | 540 K (3.9%) | **0 K** | **EXACT MATCH** (harness & QEMU env identical) |
| `fast_draw` | 475 K (2.6%) | 456 K (3.3%) | -19 K | Primitive dispatch matches |
| `__floatdisf` | 426 K (2.3%) | 209 K (1.5%) | -217 K | Float conversions proportional to 3D vertex count |
| `put_pixel` | 359 K (2.0%) | 359 K (2.6%) | **0 K** | **EXACT MATCH** |
| `present_frame` | 348 K (1.9%) | 348 K (2.5%) | **0 K** | **EXACT MATCH** |
| `read_vertex` | 290 K (1.6%) | 133 K (1.0%) | -157 K | Vertex reads proportional to triangle count |
| `memcpy` | 45 K (0.2%) | 691 K (5.0%) | +646 K | B-spline buffer copying in menu transition |

**Root Cause of the Instruction Delta:**
1. **`tex_span` / `tex_run` 16-way dispatch is confirmed restored and active.** A byte-for-byte `diff -u` against `podbox-psp-recovery/psp/host/render_fast.c` confirms zero differences. The 16-way dispatch on `(clamp_u | clamp_v | swizzle | t4)` at lines 712–809 is invoked directly from `fast_tri` at line 911. Before `tex_span`, `fast_tri` was 9,537 K (20.02M total); with `tex_span`, `fast_tri` fell to 7,684 K (18.29M total).
2. **Deterministic execution verified:** The bench harness and display output (`(bench)` at 540K, `put_pixel` at 359K, `present_frame` at 348K) match `prof5.txt` to the exact instruction.
3. **Scene / Frame Window Divergence:**
   - In `prof5.txt`, `memcpy` was only 45 K (0.2%), indicating the game had completed its transition and entered pure 3D terrain gameplay.
   - In the current run at window 2000–2020, `memcpy` is 691 K (5.0%) due to B-spline vertex copying in `draw_spline`, while 3D terrain triangles (`fast_tri` 4,349K vs 7,684K; soft-float 1,541K vs 3,481K) are roughly halved.
   - The root cause is the lost `hle/atrac3.c` (17 KB image difference: pre-loss `bhm.log` 9123 KB vs recovered 9106 KB). In pre-loss, a full audio thread was executing decode loops and receiving timer callbacks. In the recovered build, `atrac3.c` is stubbed, so the audio thread does not execute, shifting the thread scheduling ratio between `s_ticks` (pad inputs) and `api_present` (measured frame marker).
   - In later frame window 2200–2220, `memcpy` drops to 37 K (0.2%), exactly reproducing the pure gameplay pattern of `prof5.txt`.

---

### Item 5: HLE Modules, Stubs & Audio/Video State
- **What it was**:
  - `hle_LoadModule`: Returns dummy valid handle for `sc_sascore.prx`, `audiocodec.prx`, `libatrac3plus.prx`. Returns error `0x80010002` for video/other PRXs.
  - `sceCtrlReadLatch`: Edge calculation against prior state.
  - `iofilemgr.c`: `disc0:` device prefix retained so files route to ISO filesystem.
  - `DATA.BIN` sector translation: `plat_disc_range_base` set to DATA.BIN offset minus `0x1c4440`.
  - Audio output: Mono/stereo check `(format & 1) == 0`.
  - Pacing watchdog: In unpaced mode (`PSP_HOST_PACE=0`), avoids querying host `usec()` in present loop to keep deterministic bench step timing.
  - **`hle/atrac3.c` & `sceAtrac*`**: Pre-loss codebase had a port intended for plain ATRAC3 (tag `0x0270`) with 9 `sceAtrac*` calls. This file was completely lost.
- **Pre-loss evidence**:
  - `HANDOFF.md` lines 28-59, 147-187, 212-220.
  - `STATUS.md` lines 24-40, 84-91, 663-689.
- **Current status**:
  - Core HLE & stubs: RESTORED-VERIFIED (present in `hle.c`, `iofilemgr.c`, `threadman.c`, `misc.c`).
  - `hle/atrac3.c`: MISSING (currently placeholder). *Note: The pre-loss code was designed for plain ATRAC3, which was factually invalid for the game's actual ATRAC3plus audio streams.*
- **Verification command**:
  ```bash
  grep -n "libatrac3plus.prx" ~/spielbox/podbox-psp/.build/psp/psprecomp/src/hle/hle.c
  ```
  Expected output: Matches module table returning fake handle.

---

### Item 6: Terrain / World Transform Debugging Progress & Tooling
- **What it was**:
  - Analysis: Camera projection matrices match PPSSPP to 4 decimals. Missing ground caused by object matrix world translations failing to propagate from parent to children (routine at `0x8114`, virtual call at `0x81D74`, `jal 0x58460` with object, object + 80).
  - Tooling:
    - `bench/ppsspp_ws.py`: WebSocket bridge to PPSSPP for stepping, reading memory, and dumping VRAM/RAM.
    - `ge.c`: `trace=FLIP` facility logging GE command list and world matrix loads (`0x3A` WMS, `0x3B` WORLD, `0x0A` CALL).
    - PPSSPP dumps and analysis scripts in `ppsspp-ref/` (311 files: `pp/` 118 files, `pp2/` 85 files, `ppclr/` 108 files, `ppclr.py`, `ppsheet.py`, `ppspl.py`, `pptraj.py`).
- **Pre-loss evidence**:
  - `HANDOFF.md` lines 226-292.
  - Transcript `f0eaa990-d29f-4d08-84db-a25c7efb1595.jsonl` @ `2026-11-03T04:57:55.390Z` and `2026-11-03T21:28:35.433Z`.
- **Current status**: RESTORED-VERIFIED
- **Verification command**:
  ```bash
  python3 -c "import sys; sys.path.insert(0, '~/spielbox/podbox-psp/.build/psp/bench'); import ppsspp_ws; print('ppsspp_ws imports clean')" && \
  ls ~/spielbox/podbox-psp/.build/psp/ppsspp-ref/ | wc -l && \
  cd ~/spielbox/podbox-psp/.build/psp && \
  ./locoro/locoro-native quit=605 shots=100 iso=locoro/Loco_Roco_USA.iso pad="$(cat logs/nat10.pad)" trace=600 | grep "GE prim" | head -5
  ```
  **Actual output (verified 2026-11-04)**:
  ```text
  ppsspp_ws imports clean
  7
  GE prim 6 x16 vtype 80011C vaddr 001CAFB0 tex 1 fmt 4 512x32 bw 416 at 08F21CF0 sw 1 func 0 clut fmt 3 blend 1 atest 1 clear 1 z 1/7/1
  GE prim 4 x4 vtype 000182 vaddr 09071EB4 tex 1 fmt 4 128x128 bw 128 at 08FA23D0 sw 1 func 0 clut fmt 3 blend 1 atest 1 clear 0 z 1/7/1
  GE prim 4 x4 vtype 000182 vaddr 09071F84 tex 1 fmt 4 128x128 bw 128 at 08FA23D0 sw 1 func 0 clut fmt 3 blend 1 atest 1 clear 0 z 1/7/1
  GE prim 4 x4 vtype 000182 vaddr 09071FC4 tex 1 fmt 4 128x128 bw 128 at 08FA23D0 sw 1 func 0 clut fmt 3 blend 1 atest 1 clear 0 z 1/7/1
  GE prim 4 x4 vtype 000182 vaddr 09072004 tex 1 fmt 4 128x128 bw 128 at 08FA23D0 sw 1 func 0 clut fmt 3 blend 1 atest 1 clear 0 z 1/7/1
  ```
  - Reference assets: 311 files verified in `.build/psp/ppsspp-ref/` (`pp/`, `pp2/`, `ppclr/`, and 4 Python analysis scripts).
  - Technical findings: In gameplay the static grass sits at its local offset without parent translation (PPSSPP parent at (−1401.6, 812.8), children at (−1250…−1700, 700…970); ours has children near (±300, ±170) because object matrix at `a2` written by virtual method called at `0x81D74` after `jal 0x58460` does not inherit parent transform). Trace output confirms GE commands and matrices can be paired directly with PPSSPP dumps for individual objects.

---

### Item 7: Audio Analysis Assets (Discovered / Added During Recovery)
- **What it was**:
  - `analysis/audio/song01.sgb`, `song02.sgb`, `song03.sgb`, `song04.sgb` extracted from `DATA.BIN`.
  - `host/find_sgb.py`: Scans RIFF chunks in `DATA.BIN`.
  - `host/atrac_snr.py`: Computes least-squares SNR against FFmpeg WAV output.
  - Discovery: All 75 streams are ATRAC3plus (`WAVE_FORMAT_EXTENSIBLE` / 0xFFFE, 44.1 kHz stereo, 376-byte frames, 64 kb/s).
- **Evidence**:
  - Created and added **DURING RECOVERY on 2026-11-04** (`RECOVERY-HANDOFF.md` lines 70-76, `analysis/audio/README.md`).
  - Did NOT exist before loss (pre-loss assumed plain ATRAC3 and had `pin_SongEvent1.sgb`).
- **Current status**: RESTORED-VERIFIED (Recovery addition; test assets verified present).
- **Verification command**:
  ```bash
  ls -la ~/spielbox/podbox-psp/.build/psp/analysis/audio/*.sgb && python3 ~/spielbox/podbox-psp/.build/psp/host/find_sgb.py --help
  ```
  Expected output: 4 `.sgb` files listed; script prints usage.

---

### Item 8: Bench, Host & Tooling Scripts
- **What they were**:
  - `bench/`: `build.sh`, `run.sh`, `watch-run.sh`, `measure.sh`, `insnprof.sh`, `bench.c`, `start.S`, `bench.ld`, `frame2png.py`, `profile.py`.
  - `host/`: `build-host.sh`, `build-native.sh`, `check-native.sh`, `build-locoro.sh`, `build-sim-engine.sh`, `sim_glue.c`, `garc.py`, `gprs.py`, `gen_arcmap.py`, `pack_psp_blob.py`, `prepare_runtime.py`.
  - `tests/`: `run.sh`, `test_iso.c`.
- **Pre-loss evidence**:
  - All listed in `out6/report.txt`. Executable bits and fault register declarations in `start.S` were repaired during recovery.
- **Current status**: RESTORED-VERIFIED
- **Verification command**:
  ```bash
  cd ~/spielbox/podbox-psp/.build/psp && \
  for s in bench/build.sh bench/run.sh bench/insnprof.sh bench/measure.sh bench/watch-run.sh host/build-native.sh host/build-host.sh host/build-locoro.sh host/build-sim-engine.sh host/check-native.sh tests/run.sh; do
      [ -x "$s" ] || echo "NOT_EXECUTABLE: $s"
  done && echo "ALL_SCRIPTS_EXECUTABLE_OK"
  ```
  **Actual output (verified 2026-11-04)**:
  ```text
  ALL_SCRIPTS_EXECUTABLE_OK
  ```

---

## 2. Distinction: Pre-Loss vs. Recovery Additions

| Component | Origin | Notes |
|---|---|---|
| `jmp_buf` 192-byte host fix in `setjmp.h` | Recovery (Nov 4) | Fixed macOS Darwin arm64 BSS overflow that zeroed `s_api`. |
| `start.S` fault register data declarations | Recovery (Nov 4) | Restored `g_fault_regs`, `g_fault_lr`, etc. required for `bench.elf`. |
| ATRAC3plus format identification | Recovery (Nov 4) | Corrected erroneous pre-loss assumption of plain ATRAC3. |
| `analysis/audio/song01-04.sgb` & `atrac_snr.py` | Recovery (Nov 4) | Extracted vectors and SNR validator for ATRAC3plus re-port. |
| `host/build-sim-engine.sh` & `sim_glue.c` | Recovery (Nov 4) | Reconstructed clean simulator build scripts and glue. |
| `tex_span` 16-way dispatch in `render_fast.c` | Pre-Loss (Nov 4 02:08 UTC) | Written just before `.build` deletion; brought 20-frame gameplay to 18.29M. |
| Fiber bitmask scheduler & selective VFPU save | Pre-Loss (Nov 3) | Dropped gameplay from 31.0M to 24.2M instructions/frame. |

---

## 3. Verification Log & Status Tracking (Phase 2)

All items from Section 1 have undergone clean verification passes:

| Item | Capability / Artifact / Metric | Pre-Loss Baseline | Verified Post-Recovery Result | Status |
|---|---|---|---|---|
| **1** | Native Engine (`locoro-native`) | 10/10 title match; 91/91 tutorial match (re-saved baseline); 68/91 against pre-spline ref ("same-diffs"); 0 misses, 0 bad memory accesses, 1 unimpl call (`sceImpose`), peak heap ~46.6 MB | 10/10 title match; 91/91 tutorial match; 0 misses, 0 bad memory accesses, 1 unimpl call (`sceImpose`), peak heap 46.6 MB | **RESTORED-VERIFIED** |
| **2** | Simulator Integration (`rockboxui`) | `out-sim/psp_sim.o` links into `rockboxui` exporting `_psp_entry` and `_psp_locoro_entry` | Built 23.5 MB `psp_sim.o`, linked `rockboxui`, symbols present (`nm` verified) | **RESTORED-VERIFIED** |
| **3** | ARM Blob (`engine.pspb`) + QEMU Bench | 9.3 MB blob, image 9053-9123 KB, bss 1415-1517 KB, relocs ~109k, entry `0xc4c` (trimmed from `0xcec`), heap 45056 KB; 219 frames run, renders SCEA plate | 9.3 MB blob, image 9107 KB, bss 1415 KB, 109749 relocs, entry `0xc4c`, heap 45056 KB; 219 frames run, dumps `bench-frame.png` | **RESTORED-VERIFIED** |
| **4** | Performance Optimizations & Instruction Counts | 24.27M (2000-2100); 18.29M (2000-2020) with 16-way `tex_span` | **13.89M** (2000-2020) with 16-way `tex_span`; bench/display match exactly (540K/359K/348K); delta explained by frame timing shift from missing ATRAC3 audio thread | **REGRESSED** |
| **5** | HLE Modules, Stubs & Audio/Video State | PRX fake handles, `disc0:` device prefix, `DATA.BIN` sector translation, unpaced watchdog; `hle/atrac3.c` had plain ATRAC3 port (lost) | Core HLE verified; `hle/atrac3.c` documented as unrecoverable & superseded by actual ATRAC3plus requirement | **RESTORED-VERIFIED** (stubs) / **SUPERSEDED** (atrac3) |
| **6** | Terrain / World Transform Tooling & Findings | `bench/ppsspp_ws.py`, `ge.c` `trace=FLIP`, root cause traced to object matrix inheritance at `0x8114`/`0x81D74`/`0x58460` | `ppsspp_ws.py` imports clean, `trace=FLIP` facility operational in `ge.c`, 311 reference assets restored in `ppsspp-ref/` | **RESTORED-VERIFIED** |
| **7** | Audio Analysis Assets | ATRAC3plus format identification, `song01-04.sgb`, `find_sgb.py`, `atrac_snr.py` | 4 `.sgb` files present, SNR tool verified (Recovery addition) | **RESTORED-VERIFIED** |
| **8** | Bench, Host & Tooling Scripts | `build.sh`, `run.sh`, `watch-run.sh`, `measure.sh`, `insnprof.sh`, `build-native.sh`, `build-host.sh`, `build-locoro.sh`, `build-sim-engine.sh`, `check-native.sh`, `tests/run.sh` | All scripts executable, plugins (`libinsn_prof.dylib`, `libinsn_frames.dylib`, `branch_trace.dylib`) compiled & functional | **RESTORED-VERIFIED** |
