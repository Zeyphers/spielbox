/***************************************************************************
 * Wiki packs. A pack folder holds what wiki_pack.py writes:
 *
 *   titles.txt  "key\ttitle\tarticle\ttarget\n", sorted by key
 *   titles.off  u32 offset of each line
 *   art.idx     16 bytes an article: file, offset, packed size, size
 *   art.N       raw-deflated article markup
 *   img.idx     16 bytes a picture: file, offset, size, u16 width, height
 *   img.N       baseline JPEGs
 *
 * A key is the title folded as wiki_pack.py's fold(): lower case, accents
 * off, each run of other characters one space. The queries typed here are
 * ASCII, so folding them only lowers and collapses. Change one, change both.
 ***************************************************************************/
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "config.h"
#include "system.h"
#include "file.h"
#include "dir.h"
#include "inflate.h"
#include "kernel.h"
#include "string-extra.h"
#include "draw/jpeg_load.h"
#include "screens/wiki/wiki_pack.h"

#define TITLE_LINE 1024

struct pack
{
    char dir[MAX_PATH];
    int txt, off, art, img;     /* open files */
    int titles, articles;
};

static struct pack packs[WIKI_PACKS];
static int npacks;

static uint32_t get32(const unsigned char *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static int open_in(const struct pack *p, const char *name)
{
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s/%s", p->dir, name);
    return open(path, O_RDONLY);
}

static bool read_at(int fd, long at, void *dst, int n)
{
    return lseek(fd, at, SEEK_SET) == at && read(fd, dst, n) == n;
}

static void close_pack(struct pack *p)
{
    int *fds[4] = { &p->txt, &p->off, &p->art, &p->img };
    int k;
    for (k = 0; k < 4; k++)
        if (*fds[k] >= 0)
            close(*fds[k]);
}

int wiki_open(void)
{
    DIR *d = opendir(WIKI_DIR);
    struct dirent *e;

    npacks = 0;
    if (!d)
        return 0;
    while ((e = readdir(d)) && npacks < WIKI_PACKS)
    {
        struct pack *p = &packs[npacks];
        if (e->d_name[0] == '.')
            continue;
        snprintf(p->dir, sizeof(p->dir), WIKI_DIR "/%s",
                 (const char *)e->d_name);
        p->txt = open_in(p, "titles.txt");
        p->off = open_in(p, "titles.off");
        p->art = open_in(p, "art.idx");
        p->img = open_in(p, "img.idx");     /* a pack may have no pictures */
        if (p->txt < 0 || p->off < 0 || p->art < 0)
        {
            close_pack(p);
            continue;
        }
        p->titles = ffilesize(p->off) / 4;
        p->articles = ffilesize(p->art) / 16;
        npacks++;
    }
    closedir(d);
    srand(current_tick);
    return npacks;
}

void wiki_close(void)
{
    while (npacks)
        close_pack(&packs[--npacks]);
}

/* Line i of a pack's titles, cut into its four fields in place. */
static bool title_line(struct pack *p, int i, char *line, char **f)
{
    unsigned char o[4];
    int n, k;
    char *s;

    if (!read_at(p->off, (long)i * 4, o, 4) ||
        lseek(p->txt, get32(o), SEEK_SET) < 0 ||
        (n = read(p->txt, line, TITLE_LINE - 1)) <= 0)
        return false;
    line[n] = '\0';
    if ((s = strchr(line, '\n')))
        *s = '\0';
    for (k = 0, s = line; k < 4; k++)
    {
        f[k] = s;
        s = strchr(s, '\t');
        if (!s && k < 3)
            return false;
        if (s)
            *s++ = '\0';
    }
    return true;
}

static void fold(const char *in, char *out, int cap)
{
    int n = 0;
    bool gap = false;

    for (; *in && n < cap - 1; in++)
    {
        unsigned char c = *in;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 0x80)
        {
            if (gap && n)
                out[n++] = ' ';
            if (n < cap - 1)
                out[n++] = c;
            gap = false;
        }
        else if (c >= 'A' && c <= 'Z')
        {
            if (gap && n)
                out[n++] = ' ';
            if (n < cap - 1)
                out[n++] = c + 32;
            gap = false;
        }
        else
            gap = true;
    }
    out[n] = '\0';
}

/* The first line whose key is not below q. */
static int lower_bound(struct pack *p, const char *q, char *line)
{
    int lo = 0, hi = p->titles;
    char *f[4];

    while (lo < hi)
    {
        int mid = lo + (hi - lo) / 2;
        if (!title_line(p, mid, line, f))
            return p->titles;
        if (strcmp(f[0], q) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

int wiki_search(const char *query, struct wiki_hit *hits, int max)
{
    static char keys[16][WIKI_TITLE];
    static char line[TITLE_LINE];
    char q[WIKI_TITLE];
    int n = 0, pi, len;

    fold(query, q, sizeof(q));
    len = strlen(q);
    if (!len)
        return 0;
    max = MIN(max, 16);
    for (pi = 0; pi < npacks; pi++)
    {
        struct pack *p = &packs[pi];
        int i = lower_bound(p, q, line), taken = 0;
        char *f[4];

        for (; i < p->titles && taken < max; i++)
        {
            int id, k, at;
            if (!title_line(p, i, line, f) || strncmp(f[0], q, len))
                break;
            id = atoi(f[2]);
            for (k = 0; k < n && !(hits[k].pack == pi && hits[k].id == id);
                 k++)
                ;
            if (k < n)
                continue;       /* that article is already listed */
            taken++;
            /* insert in key order; drop what falls off the end */
            for (at = n; at > 0 && strcmp(keys[at - 1], f[0]) > 0; at--)
                ;
            if (at >= max)
                continue;
            if (n == max)
                n--;
            memmove(&hits[at + 1], &hits[at], (n - at) * sizeof(*hits));
            memmove(keys[at + 1], keys[at], (n - at) * sizeof(*keys));
            strlcpy(keys[at], f[0], WIKI_TITLE);
            hits[at].pack = pi;
            hits[at].id = id;
            strlcpy(hits[at].title, f[1], WIKI_TITLE);
            strlcpy(hits[at].target, f[3], WIKI_TITLE);
            n++;
        }
    }
    return n;
}

bool wiki_random(struct wiki_hit *hit)
{
    struct pack *p;

    if (!npacks)
        return false;
    hit->pack = rand() % npacks;
    p = &packs[hit->pack];
    if (!p->articles)
        return false;
    hit->id = (int)(((unsigned)rand() ^ ((unsigned)rand() << 15)) %
                    (unsigned)p->articles);
    hit->title[0] = hit->target[0] = '\0';
    return true;
}

struct src
{
    int fd;
    uint32_t left;
};

static uint32_t from_file(void *block, uint32_t size, void *ctx)
{
    struct src *s = ctx;
    int n = read(s->fd, block, MIN(size, s->left));
    if (n <= 0)
        return 0;
    s->left -= n;
    return n;
}

int wiki_work_size(void)
{
    return inflate_size + inflate_align;
}

int wiki_article(int pack, int id, char *dst, int cap, void *work)
{
    struct pack *p = &packs[pack];
    struct inflate_bufferctx out = { dst, dst + cap - 1 };
    unsigned char e[16];
    char name[16];
    struct src s;
    void *it = (void *)ALIGN_UP((uintptr_t)work, inflate_align);

    if (pack >= npacks || id < 0 || id >= p->articles ||
        !read_at(p->art, (long)id * 16, e, 16))
        return -1;
    snprintf(name, sizeof(name), "art.%lu", (unsigned long)get32(e));
    if ((s.fd = open_in(p, name)) < 0)
        return -1;
    s.left = get32(e + 8);
    if (lseek(s.fd, get32(e + 4), SEEK_SET) < 0)
        s.left = 0;
    /* an article longer than cap stops the inflate early; keep what came */
    inflate(it, INFLATE_RAW, from_file, &s, inflate_buffer_writer, &out);
    close(s.fd);
    *(char *)out.buf = '\0';
    return (char *)out.buf - dst;
}

static bool picture_entry(int pack, int id, unsigned char *e)
{
    struct pack *p = &packs[pack];
    return pack < npacks && p->img >= 0 && id >= 0 &&
           read_at(p->img, (long)id * 16, e, 16) && get32(e + 8);
}

bool wiki_picture_size(int pack, int id, int *w, int *h)
{
    unsigned char e[16];
    if (!picture_entry(pack, id, e))
        return false;
    *w = e[12] | e[13] << 8;
    *h = e[14] | e[15] << 8;
    return *w > 0 && *h > 0;
}

int wiki_picture(int pack, int id, struct bitmap *bm, int w, int h,
                 void *buf, int size)
{
    unsigned char e[16];
    char name[16];
    int fd, rc;

    if (!picture_entry(pack, id, e))
        return -1;
    snprintf(name, sizeof(name), "img.%lu", (unsigned long)get32(e));
    if ((fd = open_in(&packs[pack], name)) < 0)
        return -1;
    memset(bm, 0, sizeof(*bm));
    bm->data = buf;
    bm->width = w;
    bm->height = h;
    rc = -1;
    if (lseek(fd, get32(e + 4), SEEK_SET) >= 0)
        rc = clip_jpeg_fd(fd, 0, get32(e + 8), bm, size,
                          FORMAT_NATIVE | FORMAT_RESIZE | FORMAT_KEEP_ASPECT,
                          NULL);
    close(fd);
    return rc;
}
