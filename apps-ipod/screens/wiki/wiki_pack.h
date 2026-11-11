#ifndef WIKI_PACK_H
#define WIKI_PACK_H

/* Wiki packs: articles and pictures converted from Kiwix .zim files by
 * tools/wiki_pack/wiki_pack.py, one folder each in WIKI_DIR. Every folder
 * there is searched. */

#include <stdbool.h>
#include "rbpaths.h"
#include "lcd.h"

#define WIKI_DIR    ROCKBOX_DIR "/wiki"
#define WIKI_TITLE  200
#define WIKI_PACKS  8

struct wiki_hit
{
    short pack;
    int id;
    char title[WIKI_TITLE];
    char target[WIKI_TITLE];    /* the article a redirect leads to, or "" */
};

/* Finds the packs; returns how many there are. */
int wiki_open(void);
void wiki_close(void);

/* Up to max titles starting with query (case, accents and punctuation
 * ignored), from every pack, in title order and one per article. */
int wiki_search(const char *query, struct wiki_hit *hits, int max);

/* A random article from a random pack. */
bool wiki_random(struct wiki_hit *hit);

/* Unpacks an article's markup into dst, zero-terminated and cut to cap.
 * work is wiki_work_size() bytes of scratch. Returns its length or -1. */
int wiki_article(int pack, int id, char *dst, int cap, void *work);
int wiki_work_size(void);

/* A picture's stored size; false when the pack has none for that id. */
bool wiki_picture_size(int pack, int id, int *w, int *h);

/* Decodes a picture into bm, scaled to w x h, using buf of size bytes.
 * Returns the bytes used, or a negative number. */
int wiki_picture(int pack, int id, struct bitmap *bm, int w, int h,
                 void *buf, int size);

#endif /* WIKI_PACK_H */
