/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video info: runtime and resolution come from the first sequence header
 * and the first and last pack SCRs, and the thumbnail is one frame fed
 * through libmpeg2 from a window about 10% into the file. Everything is
 * plain file I/O plus the decoder; the playback engine never starts, so
 * music keeps playing while the list fills its info pane in.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "core_alloc.h"
#include "screens/video/mpeg/mpegplayer.h"
#include "screens/video/video_info.h"

/* First chunk doubles as the sequence-header search area. */
#define PROBE_CHUNK   (64*1024)
/* One window is enough: at these bitrates it holds seconds of video. */
#define THUMB_WINDOW  (768*1024)
/* Give up on files bigger than DVD resolution; the player is 320x240. */
#define THUMB_MAX_W   720
#define THUMB_MAX_H   576
/* Stop feeding after this much; a 10%-in frame shows up long before. */
#define THUMB_SCAN_MAX (4*1024*1024)

struct pack_scr
{
    bool found;
    uint32_t scr;
};

/* The SCR at the pack starting at p[0..3] == 00 00 01 BA, both pack forms.
 * Returns false when the markers do not check out. */
static bool pack_scr_at(const uint8_t *p, size_t avail, uint32_t *scr)
{
    if (avail < 10)
        return false;
    if ((p[4] >> 6) == 0x01)
    {
        /* MPEG-2 pack. */
        if (avail < 14 || !MPEG2_CHECK_PACK_SCR_MARKERS(p, 4))
            return false;
        *scr = MPEG2_PACK_HEADER_SCR(p, 4);
        return true;
    }
    if ((p[4] >> 4) == 0x02)
    {
        /* MPEG-1 pack. */
        if (!TS_CHECK_MARKERS(p, 4))
            return false;
        *scr = TS_FROM_HEADER(p, 4);
        return true;
    }
    return false;
}

/* First pack SCR scanning forward, or the last one scanning backward. */
static struct pack_scr scan_pack(const uint8_t *buf, size_t len, bool last)
{
    struct pack_scr out = { false, 0 };
    ssize_t i;

    if (last)
    {
        for (i = (ssize_t)len - 14; i >= 0; i--)
        {
            if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1
                && buf[i + 3] == 0xba
                && pack_scr_at(&buf[i], len - (size_t)i, &out.scr))
            {
                out.found = true;
                return out;
            }
        }
    }
    else
    {
        size_t i;
        for (i = 0; i + 14 <= len; i++)
        {
            if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1
                && buf[i + 3] == 0xba
                && pack_scr_at(&buf[i], len - i, &out.scr))
            {
                out.found = true;
                return out;
            }
        }
    }
    return out;
}

/* Sequence header at 00 00 01 B3: 12 bits of width, 12 of height, then
 * aspect, frame rate and the 18-bit bitrate in units of 400 bps. */
static bool seq_header_at(const uint8_t *p, size_t avail,
                          int *w, int *h, uint32_t *bitrate)
{
    uint32_t br;

    if (avail < 7)
        return false;
    *w = (p[4] << 4) | (p[5] >> 4);
    *h = ((p[5] & 0x0f) << 8) | p[6];
    br = (((uint32_t)p[7] << 10) | ((uint32_t)p[8] << 2) | (p[9] >> 6))
         & 0x3ffff;
    *bitrate = (br == 0x3ffff) ? 0 : br * 400;
    return *w > 0 && *h > 0;
}

bool video_probe(const char *path, uint32_t *dur_ticks, int *w, int *h)
{
    uint8_t *buf = NULL;
    int buf_handle = 0;
    int fd = -1;
    off_t size = 0;
    bool have_seq = false, have_dur = false;
    uint32_t bitrate = 0;
    int tw = 0, th = 0;

    *dur_ticks = 0;
    *w = *h = 0;

    buf_handle = core_alloc(PROBE_CHUNK);
    if (buf_handle <= 0)
        return false;
    buf = core_get_data(buf_handle);

    fd = open(path, O_RDONLY);
    if (fd < 0)
        goto out;
    size = ffilesize(fd);

    /* Resolution (and bitrate) from the first sequence header. */
    {
        ssize_t n = read(fd, buf, PROBE_CHUNK);
        ssize_t i;

        if (n > 0)
        {
            for (i = 0; i + 11 <= n; i++)
            {
                if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1
                    && buf[i + 3] == 0xb3
                    && seq_header_at(&buf[i], (size_t)(n - i),
                                     &tw, &th, &bitrate))
                {
                    have_seq = true;
                    break;
                }
            }
        }
    }

    /* Duration from the first and last pack SCRs. */
    {
        struct pack_scr first = { false, 0 }, last = { false, 0 };
        ssize_t n;

        lseek(fd, 0, SEEK_SET);
        n = read(fd, buf, PROBE_CHUNK);
        if (n > 0)
            first = scan_pack(buf, (size_t)n, false);
        if (size > PROBE_CHUNK)
            lseek(fd, size - PROBE_CHUNK, SEEK_SET);
        else
            lseek(fd, 0, SEEK_SET);
        n = read(fd, buf, PROBE_CHUNK);
        if (n > 0)
            last = scan_pack(buf, (size_t)n, true);
        if (first.found && last.found && last.scr > first.scr)
        {
            *dur_ticks = last.scr - first.scr;
            have_dur = true;
        }
    }

    /* Elementary streams have no packs; fall back on the bitrate. */
    if (!have_dur && have_seq && bitrate > 0 && size > 0)
    {
        uint64_t bits = (uint64_t)size * 8 * TS_SECOND;
        *dur_ticks = (uint32_t)(bits / bitrate);
        have_dur = *dur_ticks > 0;
    }

    if (have_seq)
    {
        *w = tw;
        *h = th;
    }
    close(fd);
    fd = -1;

out:
    if (fd >= 0)
        close(fd);
    if (buf_handle > 0)
        core_free(buf_handle);
    return have_seq || have_dur;
}

/* BT.601 limited-range YUV to RGB565. */
static uint16_t yuv_to_rgb565(int y, int u, int v)
{
    int c = y - 16, d = u - 128, e = v - 128;
    int r = (298 * c + 409 * e + 128) >> 8;
    int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
    int b = (298 * c + 516 * d + 128) >> 8;

    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

/* Compact the video elementary stream out of the program stream, in place.
 * libmpeg2 wants bare ES: the pack and packet headers sit inside the picture
 * data and cut slices short, which comes back as a torn frame with green
 * bands. The write cursor never overtakes the read one, so the window is
 * filtered without a second buffer. */
static ssize_t thumb_strip_ps(uint8_t *buf, ssize_t len, ssize_t start_at)
{
    ssize_t in = 0, out = 0;

    if (start_at < 0 || start_at > len)
        return 0;

    while (in + 4 <= len)
    {
        ssize_t plen, hdr, end, payload;

        if (buf[in] != 0 || buf[in + 1] != 0 || buf[in + 2] != 1)
        {
            if (in >= start_at)
                buf[out++] = buf[in];
            in++;
            continue;
        }

        if (buf[in + 3] == 0xba)                    /* pack header */
        {
            if (in + 14 > len)
                return out;
            if ((buf[in + 4] & 0xc0) == 0x40)       /* mpeg-2 */
                in += 14 + (buf[in + 13] & 7);
            else if ((buf[in + 4] & 0xf0) == 0x20)  /* mpeg-1 */
                in += 12;
            else
                in += 5;
            continue;
        }
        if (buf[in + 3] == 0xb9)                    /* program end */
        {
            in += 4;
            continue;
        }
        if (buf[in + 3] == 0xbb || buf[in + 3] == 0xbe) /* system hdr, padding */
        {
            if (in + 6 > len)
                return out;
            in += 6 + ((buf[in + 4] << 8) | buf[in + 5]);
            continue;
        }

        if (buf[in + 3] < 0xbd)                     /* elementary start code */
        {
            int k;

            if (in >= start_at)
            {
                for (k = 0; k < 4; k++)
                    buf[out++] = buf[in + k];
            }
            in += 4;
            continue;
        }

        if (in + 6 > len)
            return out;
        plen = (buf[in + 4] << 8) | buf[in + 5];
        if (plen == 0)                              /* unbounded: next pack */
        {
            ssize_t nxt = in + 4;

            while (nxt + 4 <= len
                   && !(buf[nxt] == 0 && buf[nxt + 1] == 0 && buf[nxt + 2] == 1
                        && (buf[nxt + 3] == 0xba || buf[nxt + 3] == 0xe0)))
                nxt++;
            in = nxt;
            continue;
        }
        plen += 6;
        if (in + plen > len)
            plen = len - in;

        if (buf[in + 3] < 0xe0)                     /* audio, private: drop */
        {
            in += plen;
            continue;
        }

        if (in + 9 > len)
            return out;
        if ((buf[in + 6] & 0xc0) == 0x80)           /* mpeg-2 PES header */
        {
            hdr = 9 + buf[in + 8];
        }
        else
        {
            /* An mpeg-1 packet header is six bytes plus an optional STD
             * buffer and timestamps, and files disagree about which they
             * carry, so find the first start code in the packet instead of
             * trusting the arithmetic. */
            ssize_t j;

            hdr = 6;
            for (j = in + 6; j + 4 <= in + plen && j - in < 40; j++)
            {
                uint8_t sc = buf[j + 3];

                if (buf[j] == 0 && buf[j + 1] == 0 && buf[j + 2] == 1
                    && (sc <= 0xaf || sc == 0xb2 || sc == 0xb3
                        || sc == 0xb5 || sc == 0xb8))
                {
                    hdr = j - in;
                    break;
                }
            }
        }
        end = in + plen;
        payload = in + hdr;
        if (hdr >= plen || end <= start_at)
        {
            in = end;
            continue;
        }
        if (payload < start_at)
            payload = start_at;
        memmove(buf + out, buf + payload, (size_t)(end - payload));
        out += end - payload;
        in = end;
    }

    return out;
}

bool video_thumb(const char *path, uint16_t *out, int box_w, int box_h,
                 int *tw, int *th, int *xoff, int *yoff)
{
    int pool_handle = 0, feed_handle = 0;
    uint8_t *feed = NULL;
    int fd = -1;
    off_t size, start;
    mpeg2dec_t *dec = NULL;
    const mpeg2_info_t *info;
    const mpeg2_sequence_t *seq = NULL;
    bool got_frame = false;
    ssize_t fed = 0;
    int x, y;

    *tw = *th = *xoff = *yoff = 0;
    for (y = 0; y < box_h; y++)
        for (x = 0; x < box_w; x++)
            out[y * box_w + x] = 0;

    /* The decoder pool is global state shared with the engine, which is
     * never running while the list is up, so borrowing it here is safe. */
    pool_handle = core_alloc(LIBMPEG2_ALLOC_SIZE + 64 * 1024);
    feed_handle = core_alloc(THUMB_WINDOW);
    if (pool_handle <= 0 || feed_handle <= 0)
        goto out;
    if (!mpeg_alloc_init(core_get_data(pool_handle),
                         LIBMPEG2_ALLOC_SIZE + 64 * 1024))
        goto out;
    feed = core_get_data(feed_handle);

    fd = open(path, O_RDONLY);
    if (fd < 0)
        goto out;
    size = ffilesize(fd);
    if (size <= 0)
        goto out;

    dec = mpeg2_init();
    if (!dec)
        goto out;
    info = mpeg2_info(dec);

    /* One window from 10% in; below it the file is all header, above it
     * the seek gets long, and a window holds seconds of video anyway. */
    start = size / 10;
    if (start + THUMB_WINDOW > size)
        start = size > THUMB_WINDOW ? size - THUMB_WINDOW : 0;
    lseek(fd, start, SEEK_SET);
    {
        ssize_t n = read(fd, feed, THUMB_WINDOW);
        ssize_t seq = -1, pack = -1, off, p;

        if (n <= 0)
            goto out;

        /* Anchor on the pack that carries a sequence header. A pack header
         * is where the program stream's structure is known, so the demux
         * follows packet lengths instead of hunting start codes through
         * picture data, and the sequence header is where a picture can
         * start without losing its top slices. */
        for (p = 0; p + 4 <= n; p++)
        {
            if (feed[p] == 0 && feed[p + 1] == 0 && feed[p + 2] == 1
                && feed[p + 3] == 0xb3)
            {
                seq = p;
                break;
            }
        }
        if (seq < 0)
            goto out;
        for (p = seq; p >= 0; p--)
        {
            if (feed[p] == 0 && feed[p + 1] == 0 && feed[p + 2] == 1
                && feed[p + 3] == 0xba)
            {
                pack = p;
                break;
            }
        }
        off = (pack >= 0 && seq - pack < 8192) ? pack : seq;

        /* Hand the decoder the bare video stream from the sequence header. */
        fed = thumb_strip_ps(feed + off, n - off, seq - off);
        if (fed <= 0)
            goto out;
        mpeg2_buffer(dec, feed + off, feed + off + fed);
    }

    while (fed < THUMB_SCAN_MAX && !got_frame)
    {
        mpeg2_state_t state = mpeg2_parse(dec);

        if (state == STATE_BUFFER)
            break; /* window exhausted */
        /* Anything else -- pictures, slices, resyncs -- just keeps the
         * decoder moving; an invalid stretch is the mid-stream start. */
        if (state == STATE_SEQUENCE && info->sequence)
            seq = info->sequence;
        if (state == STATE_SLICE || state == STATE_END)
        {
            if (info->display_fbuf)
                got_frame = true;
        }
        (void)fed;
    }

    if (got_frame && seq && seq->display_width > 0 && seq->display_height > 0
        && seq->display_width <= THUMB_MAX_W
        && seq->display_height <= THUMB_MAX_H && info->display_fbuf
        /* The sampler below assumes 4:2:0. */
        && seq->chroma_width * 2 == seq->width
        && seq->chroma_height * 2 == seq->height)
    {
        const uint8_t *sy = info->display_fbuf->buf[0];
        const uint8_t *su = info->display_fbuf->buf[1];
        const uint8_t *sv = info->display_fbuf->buf[2];
        int sw = (int)seq->width, sh = (int)seq->height;
        int dw = (int)seq->display_width, dh = (int)seq->display_height;
        int fw, fh, ox, oy;

        /* Fit the display size into the box, keeping the ratio. */
        fw = (dw * box_h) / dh;
        if (fw <= box_w)
        {
            fh = box_h;
        }
        else
        {
            fw = box_w;
            fh = (dh * box_w) / dw;
        }
        ox = (box_w - fw) / 2;
        oy = (box_h - fh) / 2;

        for (y = 0; y < fh; y++)
        {
            int src_y = (y * sh) / fh;
            for (x = 0; x < fw; x++)
            {
                int src_x = (x * sw) / fw;
                int yy = sy[src_y * sw + src_x];
                int uu = su[(src_y / 2) * (sw / 2) + src_x / 2];
                int vv = sv[(src_y / 2) * (sw / 2) + src_x / 2];
                out[(oy + y) * box_w + ox + x] =
                    yuv_to_rgb565(yy, uu, vv);
            }
        }
        *tw = fw;
        *th = fh;
        *xoff = ox;
        *yoff = oy;
    }
    else
    {
        got_frame = false;
    }

out:
    if (dec)
        mpeg2_close(dec);
    if (fd >= 0)
        close(fd);
    if (pool_handle > 0)
        core_free(pool_handle);
    if (feed_handle > 0)
        core_free(feed_handle);
    return got_frame && *tw > 0 && *th > 0;
}
