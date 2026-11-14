# Incident: iPod storage unreadable, 2026-11-13

Player: iPod Classic (6G) with a 256 GB microSD on an iFlash adapter
(`iFlash-P`), running this fork of Rockbox 2d8624d6e7 line.

This file records what was changed in the firmware today, what was done to the
player, what the disk looks like now, and which causes the evidence supports.
It is written to be read by someone who was not here.

## 1. Summary

The work today was performance and test tooling for the Undertale port: three
native fastpaths for projectile-heavy fights were committed, and a framework
was built so the player can run scripted tests on its own. On the first attempt
to use that framework, the player stopped being able to mount its own storage.
The volume's filesystem index is gone -- the partition table is intact, the
boot record is not. The data underneath appears to still be there.

Nothing in this repository was written to the player outside
`/Undertale/tests/`, and no repair, format or filesystem tool was run against
it from either computer. The music has no full backup on this Mac: the two
folders that look like backups (`ipod-backups`, `iPod Music Backup`) hold
about 900 MB together.

## 2. Code changes, this session

All on branch `undertale-games`, each merged into `main`:

| Commit | What |
| --- | --- |
| `a75be5de39` | Device test framework: `ut_devtest.{c,h}`, engine hooks, plugins hooks, boot hook, `scripts/devtest.sh`, `tests/01-start.txt`, `tests/02-firestorm.txt` |
| `7faa968e2d` | `devtest.sh` says what the cable has to do (eject does not reboot) |
| `152ac2d341` | `devtest.sh` mentions the power cycle |
| `3bae4b4b40` | Scripts keep their room unless asked, and get a 600-frame default budget |
| `6229677b01` | Hold switch aborts a run; each script shows "Test n/m" |
| `ed0921cfce` | A queued test does not run when the boot has the cable in |

Files touched: `apps-ipod/SOURCES`, `apps-ipod/main.c`,
`apps-ipod/games/undertale/{undertale.c,undertale.h,ut_engine.c,ut_devtest.c,ut_devtest.h}`,
`scripts/devtest.sh`, `tests/*.txt`.

Earlier, already on `main` before today's test work: `8f4ab27460` (native
per-projectile Steps), `bc7e868dec` (1:1 sprite row copy), `e56202cd8b`,
`fd390b4b94`.

I want to be precise that the test framework is the only new thing that
*writes* anything to the player: `ut_devtest_shot()` writes one PPM per
requested frame (640x480x3 = 921,600 bytes each), `ut_devtest_script_end()`
appends a line to `results.txt`, `ut_log()` appends to `log.txt`. The two
scripts queued today asked for three frames each.

## 3. What was put on the player

1. Flashed `6b4ddbba35-261113` (fastpath work, before today's test framework).
2. Flashed `bbff8cb87b-261114` (test framework, before the last three fixes).
3. Pushed `tests/01-start.txt` and `tests/02-firestorm.txt` plus a zero-byte
   `/Undertale/tests/queue` marker, which arms the batch.
4. That queue marker is very likely still present: the batch never reported
   finishing, and `ut_devtest_report()` is the only thing that removes it.

Because the marker is still there, every boot that finds it runs the batch
again (`ed0921cfce` was written to stop that from happening while plugged in,
but it is **not flashed** -- the player runs `bbff8cb87b`).

## 4. Timeline

1. Framework built, sim and hardware builds green, `check.sh` passing.
2. Flashed `bbff8cb87b`, pushed the queue, ejected. Eject does not reboot
   Rockbox, so the batch did not run then.
3. Player restarted, batch started at boot. It was never seen to finish: the
   screen stayed on Undertale and the Mac never saw a disk again.
4. Roughly six power cycles and hard resets followed, in various modes, while
   trying to get a USB view: normal reboot, restart with cable in, Apple
   firmware, bootloader USB mode, `SELECT+RIGHT` USB mode.
5. First mounts of the Apple firmware failed with "unrecognized filesystem",
   then the player itself reported `No partition found (rc)` with
   `P0 T0C`, and the Apple firmware said the disk might be corrupted.

The sequence in step 4 is the important part: several of those resets happened
while the player was inside a test run, i.e. with Rockbox's FAT driver holding
dirty state and with file writes in flight.

## 5. What the disk looks like now (read-only evidence)

Measured through the bootloader's USB mode on the Windows PC, which is the only
view that reads 512-byte sectors:

- Disk reports 255,869,321,216 bytes, MBR, 512-byte logical sectors.
- MBR partition 2: offset 32256, size 8,388,608, type unknown -- **all zeros**
  where its boot record would be.
- MBR partition 1: offset **8,453,120**, size **17,171,415,040**, type FAT32.
- Where that partition's boot record belongs: **not a boot record**. Reads
  return a run of ascending 4-byte values (`01 2F 1C 00`, `02 2F 1C 00`,
  `03 2F 1C 00` ...), continuing across sectors. That is file content, a table
  of offsets, not a volume header.
- At 1 GB, 5 GB, 17 GB, 20 GB: dense, plausible compressed-audio data.
- At 250 GB: zeros.
- Windows sees `F:` with no filesystem and size 0; macOS sees no volume at all;
  Rockbox cannot mount it; the Apple firmware calls it corrupt.

Also worth recording, because it confused every host reading: **the adapter
reports different geometry in different modes**. The Apple firmware presents
4096-byte logical sectors (partition table then reads as starting at 258048
with a bogus 0x3F entry, and macOS refuses FAT32 on 4K logical blocks); the
bootloader USB mode merges 8 sectors and presents a sane 512-byte view; macOS
in the healthy Rockbox USB mode reported yet another capacity. The host views
were never of the same disk layout, which is why three tools disagreed about
capacity and partitions all afternoon.

The number that matters: in the one consistent view, the FAT32 partition is
17.17 GB inside a 256 GB card, with 238 GB unallocated. That layout is itself
unusual for an iPod, which normally fills the disk.

## 6. What has not been done

- No repair, `chkdsk`, `fsck`, `format`, `restore`, or partition write.
- `fsck_msdos -n` was attempted on the Mac once; the OS refused it before it
  read anything (`Operation not permitted`), so it did nothing.
- Raw reads on macOS were blocked for the same reason; the only raw reads that
  ever succeeded were on the Windows PC, and they were read-only.
- The only writes to the player were: the two firmware flashes (both completed
  and booted), the test scripts and queue marker under `/Undertale/tests/`,
  and whatever the game itself wrote in its own test runs.

## 7. Candidate causes

Ordered by how well the evidence supports them. These are assessments, not
findings.

**a. Power cut while Rockbox had writes in flight (most likely).** The batch
writes a 900 KB PPM per requested frame, appends to `log.txt`, and the engine
writes saves; the player was then reset by hand, repeatedly, several times
inside a run. A FAT volume interrupted mid-write leaves its dirty flag set, a
partial cluster chain, and -- if the interruption lands on the FAT or the boot
sector -- exactly the signature seen here: an index that no longer exists while
the data does. This is also the ordinary way FAT32 volumes are lost in the
field, and it needs no exotic explanation.

**b. Repeated boots against a dirty volume.** Once the volume was dirty, each
boot re-ran the batch and each mount attempt had to reconcile a dirty FAT; each
abort left it dirty again. This does not start a corruption, but it is a good
way to turn one into something worse, and it is what made the trap: with
`ed0921cfce` unflashed, a plugged-in boot could never reach USB mode.

**c. The adapter's inconsistent sector geometry.** The iFlash's USB bridge
reports 4096-byte sectors from the Apple firmware and an 8x-merged 512 view
from the bootloader, and it handed macOS a partition table that points at
258048 bytes. If a *write* ever went through that bridge while it was in the
wrong geometry, it would land on the wrong sectors -- a wiped volume header is
exactly what that looks like. The counter-evidence: Rockbox writes natively
through its own SD driver, not through the bridge, and the only host writes
today (two flashes, one file copy) were in the mode that mounted correctly and
each produced a booting player. So this is plausible for the *unreadability*
and weaker for the *damage*.

**d. Card or adapter failure, or a card that is not the capacity it claims.**
A 17.17 GB FAT partition on a 256 GB card, zeros at 250 GB, and content at
20 GB are all consistent with a card/adapter that is not behaving like a
straight 256 GB device. A failing card also returns stable nonsense in places,
which matches some of the probe reads. This cannot be ruled out without the
card in a reader.

**e. The firmware flashes themselves (least likely).** Each `unzip` completed,
`sleep`/`sync` ran, and the player booted the new build both times. An
interrupted flash would have damaged `.rockbox`, not the volume's boot record,
and the player did boot.

## 8. Mistakes made here

- The test framework's first version had no way out of a stuck run and no
  guard against running while plugged in, so the first use created a state the
  player could not leave. Both are fixed in the tree and not yet flashed.
- Tests that write files unattended, on a player whose only host link is USB
  mass storage, should have been treated as write-risky from the start:
  fewer frames, shorter runs, and a clean eject-and-wait rather than hand
  resets.
- I told the user the music was also in the two backup folders before checking
  them. They hold ~900 MB, not a library. That was wrong and should not have
  been said without looking.

## 9. Recovery plan

1. microSD out of the iFlash, into a USB reader. That removes the adapter and
   its geometry from the loop.
2. **Image the card before anything writes to it.** 137-256 GB against 272 GB
   free on `E:` on the Windows PC.
3. Copy the music out of the image first (`iPod_Control/Music`), then run
   filesystem recovery against a *copy* of the image, never the card.
4. If the index cannot be rebuilt, carve by file signature (`.m4a`/`.mp3`);
   audio is usually recoverable, filenames and folders are not.
5. Only then re-flash (`2d8624d6e7` or later) and clear
   `/Undertale/tests/queue` before the player is used again.

## 10. Preventative changes already in the tree

- `ed0921cfce`: a queued test only runs on a boot **on battery**, so a
  plugged-in boot always reaches USB mode.
- `6229677b01`: the Hold switch aborts a run, which is the only input a script
  cannot fake, and each script announces itself.
- `3bae4b4b40`: a script without a frame budget stops at 600 frames instead of
  running forever.

Still worth doing, not done: avoid the PPM-per-frame cost by dumping fewer
frames or a smaller format, and have the engine flush/close its files before a
run ends so a reset has less to lose.
