#!/usr/bin/env python3
"""Re-encodes a pack's pictures to wiki_pack.py's current size and quality,
which takes under an hour where converting the .zim again takes days.

    python shrink_pictures.py pack_dir out_dir [jobs]

Writes img.N and img.idx to out_dir; the articles and titles are unchanged,
so copy art.*, titles.* from pack_dir beside them.
"""
import os, struct, sys
from itertools import islice
from multiprocessing import Pool
from wiki_pack import Split, jpeg


def one(job):
    blob, w, h = job
    r = jpeg(blob) if blob else None
    return r if r else (b"", (0, 0))


def main(src, out, jobs=os.cpu_count()):
    os.makedirs(out, exist_ok=True)
    idx = open(os.path.join(src, "img.idx"), "rb").read()
    files, dst, old, new = {}, Split(out, "img"), 0, 0
    entries = [struct.unpack_from("<IIIHH", idx, i) for i in range(0, len(idx), 16)]

    def blobs(chunk):
        for f, off, size, w, h in chunk:
            if not size:
                yield b"", w, h
                continue
            if f not in files:
                files[f] = open(os.path.join(src, "img.%d" % f), "rb")
            files[f].seek(off)
            yield files[f].read(size), w, h

    with Pool(jobs) as pool:
        for start in range(0, len(entries), 20000):
            chunk = entries[start:start + 20000]
            for (f, off, size, w, h), (blob, (nw, nh)) in zip(
                    chunk, pool.imap(one, blobs(chunk), chunksize=64)):
                old += size
                new += len(blob)
                if blob:
                    at = dst.add(blob)
                else:
                    at = (0, 0, 0)
                dst.idx.write(struct.pack("<IIIHH", *at, nw, nh))
            print("pictures", min(start + 20000, len(entries)), "of", len(entries),
                  "%.1f -> %.1f GB" % (old / 1e9, new / 1e9), flush=True)
    dst.close()


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], *map(int, sys.argv[3:4]))
