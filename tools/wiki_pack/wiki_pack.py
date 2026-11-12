#!/usr/bin/env python3
"""Turns a Kiwix Wikipedia .zim into a PodBox wiki pack.

    python wiki_pack.py wikipedia_en_all_maxi.zim out/wikipedia [jobs]

Copy the output folder to /.rockbox/wiki/ on the player; every folder there
is searched. Needs libzim, lxml and Pillow.

Pack files (all little-endian):
  art.N   articles, each raw-deflated markup (below), split under 4 GB
  art.idx per article: u32 file, u32 offset, u32 packed size, u32 size
  img.N   pictures, baseline JPEGs of at most 200 pixels a side
  img.idx per picture: u32 file, u32 offset, u32 size, u16 width, u16 height
  titles.txt  "key<TAB>title<TAB>article<TAB>target title", sorted by key;
              redirects carry the title they lead to, articles leave it empty
  titles.off  u32 offset of each line

Markup is one block per line, its first character the kind:
  T title   2/3/4 heading   P paragraph   L list item   K key<TAB>value
  I picture<TAB>caption
"""
import os, re, sys, zlib, struct, unicodedata, posixpath, io
from urllib.parse import unquote
from itertools import islice
from multiprocessing import Pool
from libzim.reader import Archive
import lxml.html
from PIL import Image

SPLIT = 3_800_000_000
MAX_MARKUP = 200_000                # longer articles are cut off
MIN_PIC = 48                        # smaller pictures are icons and flags
FIT = (200, 200)                    # longest side; the viewer scales it up
QUALITY = 40

SKIP_CLASS = re.compile(r"\b(navbox|reflist|references|mw-references-wrap|"
                        r"sidebar|metadata|ambox|hatnote|mw-editsection|"
                        r"noprint|catlinks|reference|mw-empty-elt|shortdescription|"
                        r"vertical-navbox|side-box|portalbox|toc)\b")
SKIP_TAGS = {"style", "script", "link", "meta", "noscript", "sup"}
PRONOUNCED = re.compile(r"\s*\((?:/|[^()]*pronunciation)[^()]*\)")
END_SECTIONS = {"references", "see also", "external links", "notes",
                "further reading", "bibliography", "sources", "citations",
                "footnotes", "notes and references", "works cited"}


def fold(s):
    """The search key: lower case, accents off, punctuation as single spaces."""
    s = unicodedata.normalize("NFKD", s.lower())
    s = "".join(c for c in s if not unicodedata.combining(c))
    return " ".join(re.findall(r"[^\W_]+", s))


def clean(s):
    return " ".join(s.replace("​", "").split())


def text(el):
    out = []

    def go(e):
        if not isinstance(e.tag, str):
            return
        if (e.tag in SKIP_TAGS or SKIP_CLASS.search(e.get("class", "")) or
                "none" in e.get("style", "").replace(" ", "")):
            return                          # display:none copies of dates
        if e.tag == "img":
            out.append(e.get("alt", ""))       # maths renders as a picture
        elif e.tag == "br" or (e.tag == "li" and out):
            out.append(", ")
        out.append(e.text or "")
        for c in e:
            go(c)
            out.append(c.tail or "")
    go(el)
    return clean("".join(out))


def article(path, html):
    """Markup for one article, its pictures named by zim path."""
    root = lxml.html.fromstring(html)
    body = root.find_class("mw-parser-output")
    if not body:
        return None
    out, base, skipping = [], posixpath.dirname(path), [False]

    def picture(img, caption):
        src = img.get("src", "")
        try:
            w, h = int(img.get("width", 0)), int(img.get("height", 0))
        except ValueError:
            return
        if not src or src.endswith(".svg") or w < MIN_PIC or h < MIN_PIC:
            return
        p = posixpath.normpath(posixpath.join(base, unquote(src.split("?")[0])))
        out.append("I" + p + "\t" + caption)

    def infobox(t):
        for tr in t.iter("tr"):
            img = next(tr.iter("img"), None)
            th, td = tr.find("th"), tr.find("td")
            if img is not None and (th is None or td is None):
                cap = tr.find_class("infobox-caption")
                picture(img, text(cap[0]) if cap else "")
            elif th is not None and td is not None:
                k, v = text(th), text(td)
                if k and v:
                    out.append("K" + k + "\t" + v)
            elif th is not None and text(th) and "infobox-above" not in \
                    th.get("class", ""):
                out.append("3" + text(th))

    def table(t):
        for tr in t.iter("tr"):
            cells = [text(c) for c in tr if c.tag in ("th", "td")]
            cells = [c for c in cells if c]
            if len(cells) >= 2:
                out.append("K" + cells[0] + "\t" + " · ".join(cells[1:]))
            elif cells:
                out.append("P" + cells[0])

    def walk(e):
        if not isinstance(e.tag, str) or e.tag in SKIP_TAGS:
            return
        cls = e.get("class", "")
        if e.tag in ("h2", "h3", "h4"):
            t = text(e)
            if e.tag == "h2":
                skipping[0] = t.lower() in END_SECTIONS
            if t and not skipping[0]:
                out.append(e.tag[1] + t)
            return
        if skipping[0]:
            return
        if e.tag == "table":
            if "infobox" in cls:
                infobox(e)
            elif "wikitable" in cls:
                table(e)
            return
        if SKIP_CLASS.search(cls):
            return
        if e.tag in ("p", "blockquote", "dd", "dt"):
            t = PRONOUNCED.sub("", text(e))
            if t:
                out.append("P" + t)
        elif e.tag in ("ul", "ol"):
            for li in e:
                if li.tag != "li":
                    continue
                nested = [c for c in li if c.tag in ("ul", "ol")]
                for c in nested:
                    li.remove(c)
                t = text(li)
                if t:
                    out.append("L" + t)
                for c in nested:
                    walk(c)
        elif e.tag == "figure" or "thumb" in cls.split():
            img = next(e.iter("img"), None)
            cap = e.find(".//figcaption")
            if img is not None:
                picture(img, text(cap) if cap is not None else "")
        else:
            for c in e:
                walk(c)

    walk(body[0])
    return out


def parse(job):
    path, title, html = job
    try:
        lines = article(path, html)
    except Exception:
        return None
    if not lines:
        return None
    return path, title, lines


def jpeg(blob):
    try:
        im = Image.open(io.BytesIO(blob))
        if im.mode in ("RGBA", "LA", "P"):
            im = im.convert("RGBA")
            bg = Image.new("RGB", im.size, (255, 255, 255))
            bg.paste(im, mask=im.split()[3])
            im = bg
        im = im.convert("RGB")
        im.thumbnail(FIT, Image.LANCZOS)
        b = io.BytesIO()
        im.save(b, "JPEG", quality=QUALITY, optimize=True)  # baseline: no progressive
        return b.getvalue(), im.size
    except Exception:
        return None


class Split:
    """Files name.0, name.1, ... each kept under SPLIT bytes."""
    def __init__(self, out, name):
        self.out, self.name, self.n, self.f = out, name, -1, None
        self.idx = open(os.path.join(out, name + ".idx"), "wb")

    def add(self, blob, extra=None):
        if self.f is None or self.f.tell() + len(blob) > SPLIT:
            if self.f:
                self.f.close()
            self.n += 1
            self.f = open(os.path.join(self.out, "%s.%d" % (self.name, self.n)), "wb")
        at = (self.n, self.f.tell(), len(blob))
        if extra is not None:
            self.idx.write(struct.pack("<III", *at) + extra)
        self.f.write(blob)
        return at

    def close(self):
        self.f and self.f.close()
        self.idx.close()


def html_jobs(zim):
    a = Archive(zim)
    for e in a.iter_efficient():
        if e.is_redirect:
            continue
        it = e.get_item()
        if it.mimetype.startswith("text/html"):
            yield e.path, e.title, bytes(it.content)


def pic_jobs(zim, wanted):
    for e in Archive(zim).iter_efficient():
        if not e.is_redirect and e.path in wanted:
            yield wanted[e.path], bytes(e.get_item().content)


def pic(job):
    n, blob = job
    return n, jpeg(blob)


def batches(jobs, n):
    """Feeds the pool a slice at a time: Pool.imap would read every job
    into memory ahead of the workers."""
    while True:
        b = list(islice(jobs, n))
        if not b:
            return
        yield b


def main(zim, out, jobs=os.cpu_count()):
    os.makedirs(out, exist_ok=True)
    arts, pics = Split(out, "art"), {}
    ids, titles = {}, []
    with Pool(jobs) as pool:
        for r in (r for b in batches(html_jobs(zim), 4000)
                  for r in pool.imap(parse, b, chunksize=32)):
            if not r:
                continue
            path, title, lines = r
            for i, l in enumerate(lines):
                if l[0] == "I":
                    p, cap = l[1:].split("\t", 1)
                    lines[i] = "I%d\t%s" % (pics.setdefault(p, len(pics)), cap)
            raw = ("T" + title + "\n" + "\n".join(lines)).encode()[:MAX_MARKUP]
            c = zlib.compressobj(9, zlib.DEFLATED, -15)
            packed = c.compress(raw) + c.flush()
            ids[path] = len(ids)
            titles.append((fold(title), title, ids[path], ""))
            arts.add(packed, struct.pack("<I", len(raw)))
            if len(ids) % 20000 == 0:
                print("articles", len(ids), "pictures", len(pics), flush=True)
        arts.close()
        print("articles", len(ids), "pictures", len(pics), flush=True)

        # Redirects, then the titles index.
        a = Archive(zim)
        for i in range(a.all_entry_count):
            e = a.get_entry_by_id(i)
            if e.is_redirect:
                try:
                    t = e.get_redirect_entry()
                except Exception:
                    continue
                if t.path in ids and fold(e.title):
                    titles.append((fold(e.title), e.title, ids[t.path], t.title))
        titles.sort(key=lambda t: (t[0], t[3] != "", len(t[1])))
        with open(os.path.join(out, "titles.txt"), "wb") as f, \
             open(os.path.join(out, "titles.off"), "wb") as o:
            for t in titles:
                o.write(struct.pack("<I", f.tell()))
                f.write(("%s\t%s\t%d\t%s\n" % t).encode())
        print("titles", len(titles), flush=True)

        # Pictures, written as they finish; the index goes in id order, and a
        # picture the zim lacks or that fails to decode is left empty.
        imgs, where = Split(out, "img"), [(0, 0, 0, 0, 0)] * len(pics)
        for n, r in (r for b in batches(pic_jobs(zim, pics), 20000)
                     for r in pool.imap_unordered(pic, b, chunksize=64)):
            if r:
                blob, (w, h) = r
                where[n] = imgs.add(blob) + (w, h)
        for w in where:
            imgs.idx.write(struct.pack("<IIIHH", *w))
        imgs.close()
        nxt = sum(1 for w in where if w[2])
        print("pictures written", nxt, flush=True)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], *map(int, sys.argv[3:4]))
