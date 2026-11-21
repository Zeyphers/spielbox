/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the game's audio system. Cinnamon's AudioSystem is
 * implemented here over libtremor (fixed-point Ogg Vorbis) and the game's
 * own data.win audio chunks.
 *
 * Music is an external .ogg beside game.ios and is decoded incrementally
 * from a file region. Undertale's sound effects are RIFF WAV entries in the
 * AUDO chunk; they are read on demand from the same file, a frame's worth at
 * a time, so neither kind is ever loaded whole. All voices are mixed in
 * software to 44.1 kHz stereo S16 and handed to one PCM mixer channel.
 *
 * Everything is allocated through ut_audio_mem_* so the game's heap peak
 * includes the decoder and can be reported.
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_system.h"
#include "data_win.h"
#include "file_system.h"
#include "ivorbisfile.h"
#include "stb_ds.h"

#include "ut_audio.h"
#include "ut_audio_mem.h"
#include "ut_engine.h"


#define UT_RATE             44100
#define UT_BLOCK_FRAMES     1024
#define UT_BLOCK_COUNT      24
#define UT_VOICES           8
#define UT_FIFO_FRAMES      2048
#define UT_STREAM_SLOTS     8

/* The game thread keeps the queue this far ahead, after every frame and
 * during long operations (ut_audio_pump), so a long frame cannot drain it. */
#define UT_QUEUE_TARGET     (UT_RATE * 300 / 1000)
#define UT_IDLE_HOLD        1.0f    /* seconds of quiet before the output stops */
#define UT_GAIN_ONE         65536
/* Instance and stream ids reach the game as GML reals, which are floats
 * here: above 2^24 they round, and a sound stopped by its id would be
 * missed. Every id stays below that. */
#define UT_STREAM_BASE      0x00080000
#define UT_INSTANCE_BASE    0x00100000
#define UT_INSTANCE_END     0x01000000

/* libtremor returns 24-bit-ish fixed-point samples; 16-bit output is >>9. */
#define UT_OGG_SHIFT        9

enum ut_source
{
    UT_SRC_NONE = 0,
    UT_SRC_WAV,
    UT_SRC_OGG,
    UT_SRC_PCM          /* a decoded copy in memory (struct ut_pcm) */
};

/* A byte range in a FILE, the datasource libtremor and the WAV reader share. */
struct ut_sound_cache;

/* A source: a file region, or a cached copy of one in memory. */
struct ut_io
{
    FILE *fp;
    const uint8_t *mem;
    struct ut_sound_cache *cached;
    long start;
    long size;
    long pos;
};

struct ut_voice
{
    enum ut_source source;
    bool active;
    bool paused;
    bool loop;
    bool ended;
    uint32_t id;
    uint32_t serial;
    int32_t sound_index;
    int32_t priority;

    int32_t src_rate;
    int32_t src_channels;
    int64_t src_total_frames;   /* -1 when the length is unknown */
    int32_t frame_bytes;        /* WAV only */

    int16_t fifo[UT_FIFO_FRAMES * 2];
    int32_t fifo_start;
    int32_t fifo_count;

    struct ut_io io;
    OggVorbis_File vf;
    bool ogg_open;
    int32_t wav_bits;

    struct ut_pcm *pcm;         /* the copy it plays from, or records */
    bool pcm_record;
    int64_t pcm_pos;            /* frames decoded or read since the start */

    uint32_t step;              /* 16.16 source frames per output frame */
    uint32_t frac;
    int64_t src_frames;

    int32_t base_gain;          /* asset volume, 16.16 */
    int32_t gain;               /* user gain, 16.16 */
    int32_t gain_target;
    int32_t gain_step;
    int32_t fade_left;
    float user_pitch;
    float asset_pitch;
};

struct ut_stream
{
    char *name;
    bool used;
};

struct ut_audio
{
    AudioSystem base;
    DataWin *dw;
    FileSystem *fs;
    int32_t *sound_gain;        /* per SOND index, 16.16 */
    uint32_t sound_count;
    struct ut_stream streams[UT_STREAM_SLOTS];
};

static struct ut_audio *s_audio;
static struct ut_voice s_voices[UT_VOICES];
static uint32_t s_next_id = UT_INSTANCE_BASE + 1;
static uint32_t s_serial;
static int32_t s_master_gain = UT_GAIN_ONE;
static bool s_all_paused;
static char s_dir[256];

/* The PCM mixer aligns each buffer to 4 bytes; the blocks are handed to it
 * directly, so they must start there. */
static int16_t s_blocks[UT_BLOCK_COUNT][UT_BLOCK_FRAMES * 2]
    __attribute__((aligned(4)));
static int16_t s_fill[UT_BLOCK_FRAMES * 2];
static int32_t s_fill_frames;
static volatile uint32_t s_head;
static volatile uint32_t s_tail;

static bool s_output_open;
static bool s_output_started;



static double s_frames_wanted;
static float s_idle_time;         /* seconds since the last voice ended */
static uint64_t s_frames_mixed;
static uint64_t s_decoded_frames;
static uint64_t s_decode_us;
static uint64_t s_underruns;
static uint64_t s_dropped_frames;
static int s_max_voices;

static ut_audio_capture_fn s_capture;
static void *s_capture_user;

static void voice_stop(struct ut_voice *v);

/* -------------------------------------------------------------------------
 * Tracked source I/O
 */

/* Sound effects live deep inside data.win, and on the player each open
 * and seek there walks the file's cluster chain: a typing blip cost
 * milliseconds a letter. A small sound is read once and kept, the least
 * recently played unused one making way when the cache is full. */
#define UT_SOUND_CACHE_SLOTS 96
#define UT_SOUND_CACHE_ONE (512 * 1024)
#define UT_SOUND_CACHE_BYTES (3072 * 1024)

struct ut_sound_cache
{
    uint8_t *data;
    long offset;
    long size;
    uint32_t used;
    int refs;
};

static struct ut_sound_cache s_sound_cache[UT_SOUND_CACHE_SLOTS];
static long s_sound_cache_bytes;
static uint32_t s_sound_cache_clock;

static void io_cache_release(struct ut_sound_cache *c)
{
    if (c->refs > 0)
        c->refs--;
}

static void io_cache_drop(struct ut_sound_cache *c)
{
    ut_audio_mem_free(c->data);
    s_sound_cache_bytes -= c->size;
    memset(c, 0, sizeof(*c));
}

static void io_cache_clear(void)
{
    for (int i = 0; i < UT_SOUND_CACHE_SLOTS; i++)
        if (s_sound_cache[i].data)
            io_cache_drop(&s_sound_cache[i]);
}

/* The cached copy of the region at offset in the game file, read now if
 * it is not held; NULL leaves the caller to read the file. */
static struct ut_sound_cache *io_cache_get(const char *path, long offset,
                                           long size)
{
    struct ut_sound_cache *c = NULL;
    FILE *fp;

    if (size <= 0 || size > UT_SOUND_CACHE_ONE)
        return NULL;
    for (int i = 0; i < UT_SOUND_CACHE_SLOTS; i++)
        if (s_sound_cache[i].data && s_sound_cache[i].offset == offset &&
            s_sound_cache[i].size == size)
        {
            c = &s_sound_cache[i];
            c->used = ++s_sound_cache_clock;
            c->refs++;
            return c;
        }
    for (;;)
    {
        struct ut_sound_cache *old = NULL;
        bool slot = false;

        for (int i = 0; i < UT_SOUND_CACHE_SLOTS; i++)
        {
            struct ut_sound_cache *e = &s_sound_cache[i];

            if (!e->data)
            {
                slot = true;
                continue;
            }
            if (e->refs == 0 && (!old || e->used < old->used))
                old = e;
        }
        if (slot && s_sound_cache_bytes + size <= UT_SOUND_CACHE_BYTES)
            break;
        if (!old)
            return NULL;
        io_cache_drop(old);
    }
    for (int i = 0; i < UT_SOUND_CACHE_SLOTS && !c; i++)
        if (!s_sound_cache[i].data)
            c = &s_sound_cache[i];
    c->data = ut_audio_mem_alloc((size_t)size);
    if (!c->data)
        return NULL;
    fp = fopen(path, "rb");
    if (!fp || fseek(fp, offset, SEEK_SET) != 0 ||
        fread(c->data, 1, (size_t)size, fp) != (size_t)size)
    {
        if (fp)
            fclose(fp);
        ut_audio_mem_free(c->data);
        c->data = NULL;
        return NULL;
    }
    fclose(fp);
    c->offset = offset;
    c->size = size;
    c->used = ++s_sound_cache_clock;
    c->refs = 1;
    s_sound_cache_bytes += size;
    return c;
}

static size_t io_read_at(struct ut_io *io, long offset, void *buf, size_t n)
{
    if ((!io->fp && !io->mem) || offset < 0 || offset >= io->size)
        return 0;
    if ((long)n > io->size - offset)
        n = (size_t)(io->size - offset);
    if (io->mem)
    {
        memcpy(buf, io->mem + io->start + offset, n);
        return n;
    }
    if (fseek(io->fp, io->start + offset, SEEK_SET) != 0)
        return 0;
    return fread(buf, 1, n, io->fp);
}

static size_t io_read_forward(struct ut_io *io, void *buf, size_t n)
{
    size_t got = io_read_at(io, io->pos, buf, n);

    io->pos += (long)got;
    return got;
}

static size_t io_read_cb(void *ptr, size_t size, size_t nmemb, void *ds)
{
    struct ut_io *io = ds;
    size_t bytes = size * nmemb;
    size_t got = io_read_forward(io, ptr, bytes);

    return size ? got / size : 0;
}

static int io_seek_cb(void *ds, ogg_int64_t offset, int whence)
{
    struct ut_io *io = ds;
    ogg_int64_t target;

    if (whence == SEEK_SET)
        target = offset;
    else if (whence == SEEK_CUR)
        target = io->pos + offset;
    else if (whence == SEEK_END)
        target = io->size + offset;
    else
        return -1;

    if (target < 0 || target > io->size)
        return -1;
    io->pos = (long)target;
    return 0;
}

static long io_tell_cb(void *ds)
{
    return ((struct ut_io *)ds)->pos;
}

static int io_close_cb(void *ds)
{
    struct ut_io *io = ds;

    if (io->fp)
    {
        fclose(io->fp);
        io->fp = NULL;
    }
    if (io->cached)
        io_cache_release(io->cached);
    io->cached = NULL;
    io->mem = NULL;
    return 0;
}

static bool io_open(struct ut_io *io, const char *path, long start, long size)
{
    long end;

    memset(io, 0, sizeof(*io));
    io->cached = io_cache_get(path, start, size);
    if (io->cached)
    {
        io->mem = io->cached->data;
        io->size = size;
        return true;
    }
    io->fp = fopen(path, "rb");
    if (!io->fp)
        return false;
    if (size <= 0)
    {
        fseek(io->fp, 0, SEEK_END);
        end = ftell(io->fp);
        if (end <= start)
        {
            fclose(io->fp);
            io->fp = NULL;
            return false;
        }
        size = end - start;
    }
    io->start = start;
    io->size = size;
    io->pos = 0;
    return true;
}

/* -------------------------------------------------------------------------
 * Decoded streams
 *
 * A short Ogg stream is kept as it is first decoded straight through from
 * its start, and plays from memory once whole: a looping ambience (rain,
 * water) then costs no decoding after its first pass, nor when it next
 * plays. Up to 2 MB a stream and 4 MB in all, the least recently played
 * unused one making way.
 */
#define UT_PCM_SLOTS 8
#define UT_PCM_ONE (2 * 1024 * 1024)
#define UT_PCM_BYTES (4 * 1024 * 1024)

struct ut_pcm
{
    char path[160];
    long offset;
    long size;
    int16_t *data;
    int32_t rate;
    int32_t channels;
    int64_t total;              /* ov_pcm_total, as the voice reports it */
    int64_t frames;             /* room in data */
    int64_t filled;             /* decoded so far */
    bool complete;
    bool recording;
    int refs;
    uint32_t used;
};

static struct ut_pcm s_pcm[UT_PCM_SLOTS];
static long s_pcm_bytes;
static uint32_t s_pcm_clock;

static void pcm_drop(struct ut_pcm *c)
{
    ut_audio_mem_free(c->data);
    s_pcm_bytes -= (long)(c->frames * c->channels * 2);
    memset(c, 0, sizeof(*c));
}

static void pcm_clear(void)
{
    for (int i = 0; i < UT_PCM_SLOTS; i++)
        if (s_pcm[i].data)
            pcm_drop(&s_pcm[i]);
}

static struct ut_pcm *pcm_find(const char *path, long offset, long size)
{
    for (int i = 0; i < UT_PCM_SLOTS; i++)
        if (s_pcm[i].data && s_pcm[i].offset == offset &&
            s_pcm[i].size == size && !strcmp(s_pcm[i].path, path))
            return &s_pcm[i];
    return NULL;
}

/* A new copy to record a stream into, or NULL. */
static struct ut_pcm *pcm_start(const char *path, long offset, long size,
                                int32_t rate, int32_t channels, int64_t total)
{
    long bytes = (long)(total * channels * 2);
    struct ut_pcm *c = NULL;

    if (total <= 0 || bytes > UT_PCM_ONE || strlen(path) >= sizeof(c->path) ||
        pcm_find(path, offset, size))
        return NULL;
    for (;;)
    {
        struct ut_pcm *old = NULL;

        c = NULL;
        for (int i = 0; i < UT_PCM_SLOTS; i++)
        {
            struct ut_pcm *e = &s_pcm[i];

            if (!e->data)
                c = e;
            else if (e->refs == 0 && !e->recording &&
                     (!old || e->used < old->used))
                old = e;
        }
        if (c && s_pcm_bytes + bytes <= UT_PCM_BYTES)
            break;
        if (!old)
            return NULL;
        pcm_drop(old);
    }
    c->data = ut_audio_mem_alloc((size_t)bytes);
    if (!c->data)
        return NULL;
    strcpy(c->path, path);
    c->offset = offset;
    c->size = size;
    c->rate = rate;
    c->channels = channels;
    c->total = total;
    c->frames = total;
    c->recording = true;
    c->used = ++s_pcm_clock;
    s_pcm_bytes += bytes;
    return c;
}

/* The voice stops recording: an unfinished copy is no use. */
static void pcm_abandon(struct ut_voice *v)
{
    if (v->pcm && v->pcm_record)
    {
        if (v->pcm->complete)
            v->pcm->recording = false;
        else
            pcm_drop(v->pcm);
        v->pcm = NULL;
    }
    v->pcm_record = false;
}

/* -------------------------------------------------------------------------
 * Voice setup
 */

static void voice_compact(struct ut_voice *v)
{
    int stride = v->src_channels;

    if (v->fifo_start > 0 && v->fifo_count > 0)
    {
        memmove(v->fifo, v->fifo + (size_t)v->fifo_start * stride,
                (size_t)v->fifo_count * stride * sizeof(int16_t));
    }
    v->fifo_start = 0;
}

static void voice_update_step(struct ut_voice *v)
{
    uint64_t base;
    int64_t pitch;
    uint64_t step;

    if (v->src_rate <= 0)
        return;
    base = ((uint64_t)v->src_rate << 16) / UT_RATE;
    pitch = (int64_t)(v->user_pitch * v->asset_pitch * 65536.0f);
    step = (base * (uint64_t)pitch) >> 16;
    if (step == 0)
        step = 1;
    v->step = (uint32_t)step;
}

/* s outside 16 bits has bits 15 and up differing from its sign. The
 * result is already in range, so it is returned as an int32_t that needs
 * no sign extension. On the players' ARM (no ssat) it is three
 * instructions with 0x7fff kept in a register; gcc otherwise rebuilds the
 * constant with two more each time. */
static inline __attribute__((always_inline)) int32_t ut_clip16(int32_t s)
{
#if defined(__arm__) && !defined(__thumb__)
    int32_t t;

    asm ("mov   %[t], %[s], asr #15\n\t"
         "teq   %[t], %[s], asr #31\n\t"
         "eorne %[s], %[k], %[s], asr #31"
         : [s] "+r" (s), [t] "=&r" (t)
         : [k] "r" (0x7fff)
         : "cc");
#else
    if ((s >> 15) != (s >> 31))
        s = (s >> 31) ^ 0x7fff;
#endif
    return s;
}

static bool wav_parse(struct ut_voice *v)
{
    uint8_t hdr[40];
    uint16_t format = 0;
    uint16_t channels = 0;
    uint16_t bits = 0;
    uint32_t rate = 0;
    long off = 12;
    bool have_fmt = false;
    bool have_data = false;
    long fmt_off = 0;
    long data_off = 0;
    long data_size = 0;

    if (io_read_at(&v->io, 0, hdr, 12) != 12 ||
        memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4))
        return false;

    while (off + 8 <= v->io.size && !(have_fmt && have_data))
    {
        uint8_t chunk[8];
        uint32_t len;

        if (io_read_at(&v->io, off, chunk, 8) != 8)
            break;
        len = (uint32_t)chunk[4] | ((uint32_t)chunk[5] << 8) |
              ((uint32_t)chunk[6] << 16) | ((uint32_t)chunk[7] << 24);
        if (off + 8 + (long)len > v->io.size)
            len = (uint32_t)(v->io.size - off - 8);

        if (!memcmp(chunk, "fmt ", 4) && len >= 16)
        {
            if (io_read_at(&v->io, off + 8, hdr, 16) == 16)
            {
                format = (uint16_t)(hdr[0] | (hdr[1] << 8));
                channels = (uint16_t)(hdr[2] | (hdr[3] << 8));
                rate = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) |
                       ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
                bits = (uint16_t)(hdr[14] | (hdr[15] << 8));
                fmt_off = off + 8;
                have_fmt = true;
            }
        }
        else if (!memcmp(chunk, "data", 4))
        {
            data_off = off + 8;
            data_size = (long)len;
            have_data = true;
        }
        off += 8 + (long)len + (long)(len & 1);
    }

    if (!have_fmt || !have_data)
        return false;
    if (format == 0xfffe && v->io.size >= 26)
    {
        /* WAVE_FORMAT_EXTENSIBLE: the sub-format's first two bytes must be
         * PCM for this reader to handle it. */
        uint8_t ext[26];

        if (io_read_at(&v->io, fmt_off + 24, ext, 2) != 2)
            return false;
        if ((uint16_t)(ext[0] | (ext[1] << 8)) != 1)
            return false;
    }
    else if (format != 1)
    {
        return false;
    }
    if (channels < 1 || channels > 2 || (bits != 8 && bits != 16) ||
        rate < 8000 || rate > 48000 || data_size <= 0)
        return false;

    v->source = UT_SRC_WAV;
    v->src_rate = (int32_t)rate;
    v->src_channels = channels;
    v->wav_bits = bits;
    v->frame_bytes = channels * (bits / 8);
    v->src_total_frames = data_size / v->frame_bytes;

    /* The rest of the source is the PCM data. */
    v->io.start += data_off;
    v->io.size = data_size;
    v->io.pos = 0;
    return true;
}

static bool ogg_open(struct ut_voice *v)
{
    ov_callbacks cbs;
    vorbis_info *vi;
    int rc;

    cbs.read_func = io_read_cb;
    cbs.seek_func = io_seek_cb;
    cbs.close_func = io_close_cb;
    cbs.tell_func = io_tell_cb;

    v->io.pos = 0;
    memset(&v->vf, 0, sizeof(v->vf));
    rc = ov_open_callbacks(&v->io, &v->vf, NULL, 0, cbs);
    if (rc != 0)
        return false;

    vi = ov_info(&v->vf, -1);
    if (!vi || vi->channels < 1 || vi->channels > 2 || vi->rate <= 0)
    {
        ov_clear(&v->vf);
        v->io.fp = NULL;
        return false;
    }

    v->source = UT_SRC_OGG;
    v->src_rate = (int32_t)vi->rate;
    v->src_channels = vi->channels;
    v->ogg_open = true;
    v->src_total_frames = ov_pcm_total(&v->vf, -1);
    return true;
}

static bool voice_open_region(struct ut_voice *v, const char *path,
                              long offset, long size)
{
    uint8_t magic[4];
    struct ut_pcm *c = pcm_find(path, offset, size);

    if (c && c->complete)
    {
        v->source = UT_SRC_PCM;
        v->src_rate = c->rate;
        v->src_channels = c->channels;
        v->src_total_frames = c->total;
        v->pcm = c;
        v->pcm_pos = 0;
        c->refs++;
        c->used = ++s_pcm_clock;
        return true;
    }
    if (!io_open(&v->io, path, offset, size))
        return false;
    if (io_read_at(&v->io, 0, magic, 4) != 4)
    {
        io_close_cb(&v->io);
        return false;
    }
    v->io.pos = 0;

    if (!memcmp(magic, "RIFF", 4))
    {
        if (wav_parse(v))
            return true;
    }
    else if (!memcmp(magic, "OggS", 4))
    {
        if (ogg_open(v))
        {
            v->pcm = pcm_start(path, offset, size, v->src_rate,
                               v->src_channels, v->src_total_frames);
            v->pcm_record = v->pcm != NULL;
            v->pcm_pos = 0;
            return true;
        }
    }

    io_close_cb(&v->io);
    return false;
}

static bool voice_open_sound(struct ut_voice *v, const Sound *snd)
{
    char path[512];
    bool embedded;

    embedded = (snd->flags & AUDIO_ENTRY_FLAG_IS_EMBEDDED) != 0 &&
               snd->audioFile >= 0 &&
               (uint32_t)snd->audioFile < s_audio->dw->audo.count &&
               s_audio->dw->audo.entries[snd->audioFile].present;

    if (embedded)
    {
        AudioEntry *entry = &s_audio->dw->audo.entries[snd->audioFile];
        const char *file = s_audio->dw->lazyLoadFilePath;

        if (!file || entry->dataSize == 0)
            return false;
        return voice_open_region(v, file, (long)entry->dataOffset,
                                 (long)entry->dataSize);
    }

    if (!snd->file || !snd->file[0])
        return false;
    if (snd->file[0] == '/')
        snprintf(path, sizeof(path), "%s", snd->file);
    else
        snprintf(path, sizeof(path), "%s/%s", s_dir, snd->file);
    return voice_open_region(v, path, 0, 0);
}

static bool voice_open_stream(struct ut_voice *v, const char *name)
{
    char path[512];

    if (!name || !name[0])
        return false;
    if (name[0] == '/')
        snprintf(path, sizeof(path), "%s", name);
    else
        snprintf(path, sizeof(path), "%s/%s", s_dir, name);
    return voice_open_region(v, path, 0, 0);
}

static void voice_stop(struct ut_voice *v)
{
    if (!v)
        return;
    if (v->pcm_record)
        pcm_abandon(v);
    else if (v->pcm)
        v->pcm->refs--;
    if (v->ogg_open)
    {
        ov_clear(&v->vf);
        v->ogg_open = false;
        v->io.fp = NULL;
    }
    if (v->io.fp || v->io.cached)
        io_close_cb(&v->io);
    memset(v, 0, sizeof(*v));
}

static void voice_seek(struct ut_voice *v, int64_t frame)
{
    if (frame < 0)
        frame = 0;
    if (v->src_total_frames >= 0 && frame > v->src_total_frames)
        frame = v->src_total_frames;

    if (v->source == UT_SRC_OGG && v->ogg_open)
    {
        if (ov_pcm_seek(&v->vf, frame) != 0)
            return;
        pcm_abandon(v);
        v->pcm_pos = frame;
    }
    else if (v->source == UT_SRC_WAV)
    {
        v->io.pos = frame * v->frame_bytes;
    }
    else if (v->source == UT_SRC_PCM)
    {
        v->pcm_pos = frame < v->pcm->filled ? frame : v->pcm->filled;
    }
    v->src_frames = frame;
    v->fifo_start = 0;
    v->fifo_count = 0;
    v->frac = 0;
    v->ended = false;
}

/* -------------------------------------------------------------------------
 * Incremental decode
 */

/* Frames from a whole decoded copy: what decoding would give, from memory. */
static int voice_fill_pcm(struct ut_voice *v, int room)
{
    struct ut_pcm *c = v->pcm;
    int stride = v->src_channels;
    int attempt;

    for (attempt = 0; attempt < 2; attempt++)
    {
        int64_t left = c->filled - v->pcm_pos;

        if (left > 0)
        {
            int n = left < room ? (int)left : room;

            memcpy(v->fifo + (size_t)(v->fifo_start + v->fifo_count) * stride,
                   c->data + (size_t)v->pcm_pos * stride,
                   (size_t)n * stride * sizeof(int16_t));
            v->pcm_pos += n;
            v->fifo_count += n;
            return n;
        }
        if (!v->loop || v->src_total_frames <= 0)
            break;
        v->pcm_pos = 0;
    }
    v->ended = true;
    return 0;
}

static int voice_fill_ogg(struct ut_voice *v, int room)
{
    ogg_int32_t **pcm;
    int section = 0;
    int attempt;
    long n = 0;
    int i;
    int stride = v->src_channels;
    const int16_t *rec;

    for (attempt = 0; attempt < 2; attempt++)
    {
        n = ov_read_fixed(&v->vf, &pcm, room, &section);
        if (n > 0)
        {
            s_decoded_frames += (uint64_t)n;
            break;
        }
        /* The end of a stream recorded whole: the copy is complete, and a
         * loop goes on from it instead of decoding again. */
        if (n == 0 && v->pcm_record && v->pcm_pos == v->pcm->filled &&
            v->pcm->filled > 0)
        {
            v->pcm->complete = true;
            v->pcm->recording = false;
            v->pcm->refs++;
            v->pcm_record = false;
            if (v->loop && v->src_total_frames > 0)
            {
                ov_clear(&v->vf);
                v->ogg_open = false;
                v->io.fp = NULL;
                v->source = UT_SRC_PCM;
                v->pcm_pos = 0;
                return voice_fill_pcm(v, room);
            }
        }
        if (n == 0 && v->loop && v->src_total_frames > 0)
        {
            if (ov_pcm_seek(&v->vf, 0) == 0)
            {
                pcm_abandon(v);
                v->pcm_pos = 0;
                continue;
            }
        }
        v->ended = true;
        return 0;
    }
    if (n <= 0)
    {
        v->ended = true;
        return 0;
    }

    {
        const ogg_int32_t *l = pcm[0];
        int16_t *dst = v->fifo + (size_t)(v->fifo_start + v->fifo_count) *
                                 stride;

        rec = dst;

        if (stride > 1)
        {
            const ogg_int32_t *r = pcm[1];

            for (i = 0; i < (int)n; i++)
            {
                dst[i * 2] = ut_clip16(l[i] >> UT_OGG_SHIFT);
                dst[i * 2 + 1] = ut_clip16(r[i] >> UT_OGG_SHIFT);
            }
        }
        else
        {
            for (i = 0; i < (int)n; i++)
                dst[i] = ut_clip16(l[i] >> UT_OGG_SHIFT);
        }
    }
    if (v->pcm_record)
    {
        struct ut_pcm *c = v->pcm;

        if (v->pcm_pos == c->filled && c->filled + n <= c->frames)
        {
            memcpy(c->data + (size_t)c->filled * stride, rec,
                   (size_t)n * stride * sizeof(int16_t));
            c->filled += n;
        }
        else
        {
            pcm_abandon(v);
        }
    }
    v->pcm_pos += n;
    v->fifo_count += (int)n;
    return (int)n;
}

static int voice_fill_wav(struct ut_voice *v, int room)
{
    int stride = v->src_channels;
    int attempt;
    int frames = 0;

    for (attempt = 0; attempt < 2; attempt++)
    {
        size_t got;

        if (v->wav_bits == 16)
        {
            int16_t *dst = v->fifo +
                (size_t)(v->fifo_start + v->fifo_count) * stride;

            got = io_read_forward(&v->io, dst,
                                  (size_t)room * v->frame_bytes);
        }
        else
        {
            uint8_t tmp[UT_BLOCK_FRAMES * 2];
            int16_t *dst = v->fifo +
                (size_t)(v->fifo_start + v->fifo_count) * stride;
            int want = room;
            int i;

            if (want > (int)(sizeof(tmp) / (size_t)v->src_channels))
                want = (int)(sizeof(tmp) / (size_t)v->src_channels);
            got = io_read_forward(&v->io, tmp,
                                  (size_t)want * v->frame_bytes);
            frames = (int)(got / (size_t)v->frame_bytes);
            for (i = 0; i < frames * stride; i++)
                dst[i] = (int16_t)(((int)tmp[i] - 128) << 8);
        }
        if (v->wav_bits == 16)
            frames = (int)(got / (size_t)v->frame_bytes);
        if (frames > 0 || !v->loop || v->io.size == 0)
            break;
        v->io.pos = 0;
    }

    if (frames == 0)
    {
        v->ended = true;
        return 0;
    }
    v->fifo_count += frames;
    return frames;
}

static void voice_fill(struct ut_voice *v)
{
    uint64_t t0 = ut_now_us();
    int room = UT_FIFO_FRAMES - (v->fifo_start + v->fifo_count);

    if (room <= 0)
    {
        voice_compact(v);
        room = UT_FIFO_FRAMES - v->fifo_count;
        if (room <= 0)
        {
            s_decode_us += ut_now_us() - t0;
            return;
        }
    }
    if (room < 64)
    {
        voice_compact(v);
        room = UT_FIFO_FRAMES - v->fifo_count;
    }
    if (v->source == UT_SRC_OGG)
        voice_fill_ogg(v, room);
    else if (v->source == UT_SRC_WAV)
        voice_fill_wav(v, room);
    else if (v->source == UT_SRC_PCM)
        voice_fill_pcm(v, room);
    s_decode_us += ut_now_us() - t0;
}

/* -------------------------------------------------------------------------
 * Mixing and the PCM block queue
 */

/* (a * b) >> 16, exact for a and b in [0, 65536] with a 32-bit multiply. */
static inline __attribute__((always_inline)) int32_t ut_mul16(int32_t a,
                                                               int32_t b)
{
    uint32_t lo = (uint32_t)(a & 0xffff) * (uint32_t)b;

    return (int32_t)(((uint32_t)(a >> 16) * (uint32_t)b) + (lo >> 16));
}

static inline __attribute__((always_inline))
int32_t voice_amp(const struct ut_voice *v)
{
    int32_t amp = ut_mul16(v->base_gain, v->gain);

    amp = ut_mul16(amp, s_master_gain);
    if (amp > UT_GAIN_ONE)
        amp = UT_GAIN_ONE;
    if (amp < 0)
        amp = 0;
    return amp;
}

static inline __attribute__((always_inline)) void voice_step_gain(
    struct ut_voice *v)
{
    if (v->fade_left > 0)
    {
        v->gain += v->gain_step;
        if (--v->fade_left == 0)
            v->gain = v->gain_target;
    }
}

/* Mixes up to `frames` frames of one voice into acc. The voice is pulled in
 * spans bounded by its decoded FIFO, and resampling runs only when its step
 * needs it. No call is made per sample. */
static void mix_voice(struct ut_voice *v, int32_t *acc, int frames)
{
    int done = 0;
    int stride = v->src_channels;

    while (done < frames)
    {
        int16_t *p;
        int32_t amp;
        int i, n;

        if (v->fifo_count < 2 && !v->ended)
            voice_fill(v);
        if (v->fifo_count < 1)
        {
            voice_stop(v);
            return;
        }

        amp = voice_amp(v);
        if (v->step == 65536 && v->frac == 0)
        {
            n = v->fifo_count;
            if (n > frames - done)
                n = frames - done;
            p = v->fifo + (size_t)v->fifo_start * stride;
            if (v->fade_left == 0)
            {
                int32_t *a = acc + done * 2;

                if (amp == UT_GAIN_ONE && stride == 2)
                {
                    /* (s * 65536) >> 16 is s, so a unity span needs no
                     * multiply at all. */
                    for (i = 0; i < n; i++)
                    {
                        a[i * 2] += p[i * 2];
                        a[i * 2 + 1] += p[i * 2 + 1];
                    }
                }
                else if (amp == UT_GAIN_ONE)
                {
                    for (i = 0; i < n; i++)
                    {
                        a[i * 2] += p[i];
                        a[i * 2 + 1] += p[i];
                    }
                }
                else if (amp != 0 && stride == 2)
                {
                    for (i = 0; i < n; i++)
                    {
                        a[i * 2] += (p[i * 2] * amp) >> 16;
                        a[i * 2 + 1] += (p[i * 2 + 1] * amp) >> 16;
                    }
                }
                else if (amp != 0)
                {
                    for (i = 0; i < n; i++)
                    {
                        int32_t s = (p[i] * amp) >> 16;

                        a[i * 2] += s;
                        a[i * 2 + 1] += s;
                    }
                }
            }
            else if (stride == 2)
            {
                int32_t *a = acc + done * 2;

                for (i = 0; i < n; i++)
                {
                    voice_step_gain(v);
                    amp = voice_amp(v);
                    if (amp != 0)
                    {
                        a[i * 2] += (p[i * 2] * amp) >> 16;
                        a[i * 2 + 1] += (p[i * 2 + 1] * amp) >> 16;
                    }
                }
            }
            else
            {
                int32_t *a = acc + done * 2;

                for (i = 0; i < n; i++)
                {
                    int32_t s;

                    voice_step_gain(v);
                    amp = voice_amp(v);
                    if (amp != 0)
                    {
                        s = (p[i] * amp) >> 16;
                        a[i * 2] += s;
                        a[i * 2 + 1] += s;
                    }
                }
            }
            v->fifo_start += n;
            v->fifo_count -= n;
            v->src_frames += n;
            if (v->fifo_count == 0)
            {
                v->fifo_start = 0;
                v->frac = 0;
            }
            done += n;
            continue;
        }

        {
            int32_t frac = (int32_t)v->frac;
            uint32_t step = v->step;
            int32_t l0, r0, l1, r1;
            int32_t *a = acc + done * 2;
            int produced = 0;

            p = v->fifo + (size_t)v->fifo_start * stride;
            l0 = p[0];
            r0 = stride > 1 ? p[1] : p[0];
            l1 = l0;
            r1 = r0;
            if (v->fifo_count > 1)
            {
                l1 = p[stride];
                r1 = stride > 1 ? p[stride + 1] : p[stride];
            }

            if (v->ended)
            {
                n = frames - done;
            }
            else
            {
                uint32_t limit = (uint32_t)(v->fifo_count - 1) << 16;

                n = 1 + (int)((limit - (uint32_t)frac - 1) / step);
                if (n > frames - done)
                    n = frames - done;
            }

            for (i = 0; i < n; i++)
            {
                int32_t l = l0 + (((l1 - l0) * frac) >> 16);
                int32_t r = r0 + (((r1 - r0) * frac) >> 16);

                if (v->fade_left > 0)
                {
                    voice_step_gain(v);
                    amp = voice_amp(v);
                }
                if (amp != 0)
                {
                    a[produced * 2] += (l * amp) >> 16;
                    a[produced * 2 + 1] += (r * amp) >> 16;
                }
                produced++;

                frac += (int32_t)step;
                while (frac >= 65536)
                {
                    frac -= 65536;
                    v->fifo_start++;
                    v->fifo_count--;
                    v->src_frames++;
                }
                if (v->fifo_count == 0)
                {
                    v->fifo_start = 0;
                    frac = 0;
                    break;
                }
                p = v->fifo + (size_t)v->fifo_start * stride;
                l0 = p[0];
                r0 = stride > 1 ? p[1] : p[0];
                if (v->fifo_count > 1)
                {
                    l1 = p[stride];
                    r1 = stride > 1 ? p[stride + 1] : p[stride];
                }
                else
                {
                    l1 = l0;
                    r1 = r0;
                }
            }

            v->frac = (uint32_t)frac;
            done += produced;
        }
    }
}

/* One-pole DC blocker at about 3.5 Hz. mus_story.ogg carries a +1776 DC
 * bias of its own; removing it keeps the output centred and the headroom
 * for the audible signal. State is Q12: 32-bit throughout, no 64-bit
 * multiply in the loop. */
#define UT_DC_SHIFT 12
static int32_t s_dc_x[2];
static int32_t s_dc_y[2];

/* 65503/65536 written as 1 - 1/2048 - 1/65536, which needs no multiply. */
static inline __attribute__((always_inline)) int32_t ut_dc_decay(int32_t y)
{
    return y - (y >> 11) - (y >> 16);
}

/* Clips the accumulator once and DC-blocks it in the same pass. */
static void clip_dc(int16_t *dst, const int32_t *src, int frames)
{
    int32_t xl = s_dc_x[0];
    int32_t xr = s_dc_x[1];
    int32_t yl = s_dc_y[0];
    int32_t yr = s_dc_y[1];
    int i;

    for (i = 0; i < frames; i++)
    {
        int32_t in_l = ut_clip16(src[i * 2]);
        int32_t in_r = ut_clip16(src[i * 2 + 1]);

        yl = ((in_l - xl) << UT_DC_SHIFT) + ut_dc_decay(yl);
        yr = ((in_r - xr) << UT_DC_SHIFT) + ut_dc_decay(yr);
        xl = in_l;
        xr = in_r;
        dst[i * 2] = ut_clip16((yl +
            (1 << (UT_DC_SHIFT - 1))) >> UT_DC_SHIFT);
        dst[i * 2 + 1] = ut_clip16((yr +
            (1 << (UT_DC_SHIFT - 1))) >> UT_DC_SHIFT);
    }
    s_dc_x[0] = xl;
    s_dc_x[1] = xr;
    s_dc_y[0] = yl;
    s_dc_y[1] = yr;
}

static int32_t s_acc[UT_BLOCK_FRAMES * 2] __attribute__((aligned(4)));

static void mix_frames(int16_t *dst, int frames)
{
    int vi;

    memset(s_acc, 0, (size_t)frames * 2 * sizeof(int32_t));

    for (vi = 0; vi < UT_VOICES; vi++)
    {
        struct ut_voice *v = &s_voices[vi];

        if (!v->active || v->paused)
            continue;
        mix_voice(v, s_acc, frames);
    }

    clip_dc(dst, s_acc, frames);
}

static bool any_voice_active(void)
{
    int i;

    for (i = 0; i < UT_VOICES; i++)
    {
        if (s_voices[i].active)
            return true;
    }
    return false;
}



static void queue_reset(void)
{
    s_head = 0;
    s_tail = 0;
    s_fill_frames = 0;
    s_output_started = false;
    s_dc_x[0] = s_dc_x[1] = 0;
    s_dc_y[0] = s_dc_y[1] = 0;
}

static void queue_capture(const int16_t *data, int frames)
{
    if (s_capture)
        s_capture(data, frames, s_capture_user);
}

static void queue_block(const int16_t *data, int frames)
{
    /* The capture is a record of what was mixed, not of what the output
     * accepted; a block the queue cannot hold still belongs in the WAV. */
    queue_capture(data, frames);

    if (s_head - s_tail >= UT_BLOCK_COUNT - 1)
    {
        s_dropped_frames += (uint64_t)frames;
        return;
    }

    memcpy(s_blocks[s_head % UT_BLOCK_COUNT], data,
           (size_t)frames * 2 * sizeof(int16_t));
    __asm__ __volatile__("" ::: "memory");
    s_head++;

    if (!s_output_started)
    {
        /* Let the mixer fetch the first block through the callback. Passing
         * it as initial data races with a callback that can run before the
         * tail is advanced, which makes tail outrun head. */
        s_output_started = true;
        ut_audio_output_start(NULL, 0);
    }
}

/* Mixes `want` output frames into the queue, in whole blocks. */
static void mix_queue(int want)
{
    while (want > 0)
    {
        int space = UT_BLOCK_FRAMES - s_fill_frames;
        int n = want < space ? want : space;

        mix_frames(s_fill + s_fill_frames * 2, n);
        s_fill_frames += n;
        want -= n;
        s_frames_mixed += (uint64_t)n;
        if (s_fill_frames == UT_BLOCK_FRAMES)
        {
            queue_block(s_fill, s_fill_frames);
            s_fill_frames = 0;
        }
    }
}

void ut_audio_output_next(const void **data, size_t *size)
{
    static const int16_t silence[UT_BLOCK_FRAMES * 2];

    if (s_tail == s_head)
    {
        s_underruns++;
        *data = silence;
        *size = sizeof(silence);
        return;
    }

    *data = s_blocks[s_tail % UT_BLOCK_COUNT];
    *size = UT_BLOCK_FRAMES * 2 * sizeof(int16_t);
    __asm__ __volatile__("" ::: "memory");
    s_tail++;
}

static void output_stop(void)
{
    if (s_output_started)
        ut_audio_output_stop();
    queue_reset();
}


void ut_audio_set_capture(ut_audio_capture_fn fn, void *user)
{
    s_capture = fn;
    s_capture_user = user;
}

/* -------------------------------------------------------------------------
 * Voices and sound lookup
 */

static struct ut_voice *voice_alloc(int32_t priority)
{
    struct ut_voice *best = NULL;
    int i;

    for (i = 0; i < UT_VOICES; i++)
    {
        if (!s_voices[i].active)
            return &s_voices[i];
        if (!best || s_voices[i].priority < best->priority ||
            (s_voices[i].priority == best->priority &&
             s_voices[i].serial < best->serial))
            best = &s_voices[i];
    }

    (void)priority;
    voice_stop(best);
    return best;
}

static uint32_t next_instance_id(void)
{
    if (s_next_id >= UT_INSTANCE_END)
        s_next_id = UT_INSTANCE_BASE + 1;
    return s_next_id++;
}

static bool is_sound_index(int32_t value)
{
    return value >= 0 && (uint32_t)value < s_audio->sound_count;
}

static struct ut_voice *find_instance(int32_t value)
{
    int i;

    for (i = 0; i < UT_VOICES; i++)
    {
        if (s_voices[i].active && s_voices[i].id == (uint32_t)value)
            return &s_voices[i];
    }
    return NULL;
}

static bool voice_for_value(int32_t value, struct ut_voice **first)
{
    int i;
    struct ut_voice *v = NULL;

    if (is_sound_index(value))
    {
        for (i = 0; i < UT_VOICES; i++)
        {
            if (s_voices[i].active && s_voices[i].sound_index == value)
            {
                v = &s_voices[i];
                break;
            }
        }
    }
    else
    {
        v = find_instance(value);
    }
    *first = v;
    return v != NULL;
}

static int32_t play_sound(AudioSystem *base, int32_t sound_index,
                          int32_t priority, bool loop)
{
    struct ut_voice *v;
    const Sound *snd;
    bool ok;
    int32_t user_gain;

    (void)base;


    if (sound_index >= UT_STREAM_BASE &&
        sound_index < UT_STREAM_BASE + UT_STREAM_SLOTS)
    {
        struct ut_stream *st = &s_audio->streams[sound_index - UT_STREAM_BASE];

        if (!st->used || !st->name)
            return -1;
        v = voice_alloc(priority);
        ok = voice_open_stream(v, st->name);
        snd = NULL;
        user_gain = UT_GAIN_ONE;
    }
    else
    {
        if (sound_index < 0 || (uint32_t)sound_index >= s_audio->sound_count)
            return -1;
        snd = &s_audio->dw->sond.sounds[sound_index];
        if (!snd->present)
            return -1;
        v = voice_alloc(priority);
        ok = voice_open_sound(v, snd);
        user_gain = s_audio->sound_gain[sound_index];
    }

    if (!ok)
    {
        voice_stop(v);
        return -1;
    }

    v->sound_index = sound_index;
    v->priority = priority;
    v->loop = loop;
    v->serial = ++s_serial;
    v->id = next_instance_id();
    v->base_gain = snd ? (int32_t)(snd->volume * 65536.0f) : UT_GAIN_ONE;
    if (v->base_gain <= 0)
        v->base_gain = UT_GAIN_ONE;
    if (v->base_gain > UT_GAIN_ONE)
        v->base_gain = UT_GAIN_ONE;
    v->asset_pitch = (snd && snd->pitch > 0.0f) ? snd->pitch : 1.0f;
    v->user_pitch = 1.0f;
    v->gain = v->gain_target = user_gain;
    v->fade_left = 0;
    v->fifo_start = 0;
    v->fifo_count = 0;
    v->src_frames = 0;
    v->ended = false;
    voice_update_step(v);
    v->active = true;
    return (int32_t)v->id;
}

/* -------------------------------------------------------------------------
 * Cinnamon AudioSystem vtable
 */

static void ut_audio_init(AudioSystem *base, DataWin *dw,
                          FileSystem *fs)
{
    struct ut_audio *a = (struct ut_audio *)base;
    const char *path;
    const char *slash;
    size_t i;

    a->dw = dw;
    a->fs = fs;
    a->sound_count = dw->sond.count;
    a->sound_gain = ut_audio_mem_calloc(dw->sond.count, sizeof(int32_t));
    if (a->sound_gain)
    {
        for (i = 0; i < dw->sond.count; i++)
            a->sound_gain[i] = UT_GAIN_ONE;
    }
    else
    {
        a->sound_count = 0;
    }

    path = dw->lazyLoadFilePath;
    s_dir[0] = '.';
    s_dir[1] = '\0';
    if (path)
    {
        slash = strrchr(path, '/');
        if (slash)
        {
            size_t len = (size_t)(slash - path);

            if (len >= sizeof(s_dir))
                len = sizeof(s_dir) - 1;
            memcpy(s_dir, path, len);
            s_dir[len] = '\0';
            if (len == 0)
            {
                s_dir[0] = '/';
                s_dir[1] = '\0';
            }
        }
    }

    s_audio = a;
    s_all_paused = false;
    s_frames_wanted = 0;
    arrput(base->audioGroups, dw);
    ut_log("UNDERTALE: audio from %s, %u sounds\n", s_dir,
           (unsigned)dw->sond.count);

}

static void ut_audio_destroy(AudioSystem *base)
{
    struct ut_audio *a = (struct ut_audio *)base;
    int i;

    for (i = 0; i < UT_VOICES; i++)
        voice_stop(&s_voices[i]);
    io_cache_clear();
    pcm_clear();
    output_stop();
    if (s_output_open)
    {
        ut_audio_output_stop();
        s_output_open = false;
    }

    ut_log("UNDERTALE: audio %llu frames, decoded %llu, decode %llu us, "
           "underruns %llu, dropped %llu, mem %u/%u KB\n",
           (unsigned long long)s_frames_mixed,
           (unsigned long long)s_decoded_frames,
           (unsigned long long)s_decode_us,
           (unsigned long long)s_underruns,
           (unsigned long long)s_dropped_frames,
           (unsigned)(ut_audio_mem_used() >> 10),
           (unsigned)(ut_audio_mem_peak() >> 10));

    for (i = 0; i < UT_STREAM_SLOTS; i++)
    {
        if (a->streams[i].name)
            ut_audio_mem_free(a->streams[i].name);
    }
    if (a->sound_gain)
        ut_audio_mem_free(a->sound_gain);
    arrfree(base->audioGroups);
    ut_audio_mem_free(a);
    s_audio = NULL;
}

/* Tops the queue up to UT_QUEUE_TARGET. Called after every frame and from
 * the game's long operations, which would otherwise drain the queue. */
void ut_audio_pump(void)
{
    int queued;

    if (s_all_paused || !s_output_started)
        return;
#ifdef SIMULATOR
    /* A capture records the mix timeline, not the output timeline. Top-up
     * depends on wall-clock drain and would move effects in the file. */
    if (s_capture)
        return;
#endif
    queued = (int)(s_head - s_tail) * UT_BLOCK_FRAMES + s_fill_frames;
    if (queued < UT_QUEUE_TARGET)
        mix_queue(UT_QUEUE_TARGET - queued);
}

/* Between game events: a frame of many events, a slow room's or a battle's
 * opening, would otherwise drain the queue before the frame's own pump. The
 * clock is a peripheral read, so only every 8th call looks at it. */
void ut_audio_pump_due(void)
{
    static uint32_t calls, last;
    uint32_t now;

    if (++calls & 7)
        return;
    now = ut_usec();
    if (now - last < 10000)
        return;
    last = now;
    ut_audio_pump();
}

static void ut_audio_update(AudioSystem *base, float delta_time)
{
    int want;
    int i;

    (void)base;

    if (s_all_paused)
        return;

    /* The queue is mixed ahead of what is heard, so when the last sound
     * ends its tail is still in it; and stopping the output between two
     * sounds is a click. The output runs on, topped up with silence, until
     * the game has been quiet for UT_IDLE_HOLD. */
    if (any_voice_active())
        s_idle_time = 0.0f;
    else
        s_idle_time += delta_time;
    if (!any_voice_active() &&
        (!s_output_started || s_idle_time >= UT_IDLE_HOLD))
    {
        if (s_fill_frames > 0)
        {
            queue_capture(s_fill, s_fill_frames);
            s_fill_frames = 0;
        }
        output_stop();
        return;
    }

    if (!s_output_open)
    {
        s_output_open = ut_audio_output_open();
        if (!s_output_open)
            return;
    }

    s_frames_wanted += (double)delta_time * UT_RATE;
    want = (int)s_frames_wanted;
    s_frames_wanted -= want;
    if (want < 0)
        want = 0;
    if (want > UT_RATE)
        want = UT_RATE;

    /* Game time drives the mix only until the output starts, and for a
     * capture; after that the queue tracks the output's wall clock. */
    if (!s_output_started || s_capture)
        mix_queue(want);
    ut_audio_pump();

    i = 0;
    for (int vi = 0; vi < UT_VOICES; vi++)
        i += s_voices[vi].active;
    if (i > s_max_voices)
        s_max_voices = i;
}

static void ut_audio_stop_sound(AudioSystem *base, int32_t value)
{
    int i;

    (void)base;
    for (i = 0; i < UT_VOICES; i++)
    {
        if (!s_voices[i].active)
            continue;
        if ((is_sound_index(value) && s_voices[i].sound_index == value) ||
            (!is_sound_index(value) && s_voices[i].id == (uint32_t)value))
            voice_stop(&s_voices[i]);
    }
}

static void ut_audio_stop_all(AudioSystem *base)
{
    int i;

    (void)base;
    for (i = 0; i < UT_VOICES; i++)
        voice_stop(&s_voices[i]);
    output_stop();
    s_frames_wanted = 0;
}

static bool ut_audio_is_playing(AudioSystem *base, int32_t value)
{
    struct ut_voice *v;
    int i;

    (void)base;
    if (is_sound_index(value))
    {
        for (i = 0; i < UT_VOICES; i++)
        {
            if (s_voices[i].active && !s_voices[i].paused &&
                s_voices[i].sound_index == value)
                return true;
        }
        return false;
    }
    v = find_instance(value);
    return v && !v->paused;
}

static void ut_audio_pause_sound(AudioSystem *base, int32_t value)
{
    int i;

    (void)base;
    for (i = 0; i < UT_VOICES; i++)
    {
        if (!s_voices[i].active)
            continue;
        if ((is_sound_index(value) && s_voices[i].sound_index == value) ||
            (!is_sound_index(value) && s_voices[i].id == (uint32_t)value))
            s_voices[i].paused = true;
    }
}

static void ut_audio_resume_sound(AudioSystem *base, int32_t value)
{
    int i;

    (void)base;
    for (i = 0; i < UT_VOICES; i++)
    {
        if (!s_voices[i].active)
            continue;
        if ((is_sound_index(value) && s_voices[i].sound_index == value) ||
            (!is_sound_index(value) && s_voices[i].id == (uint32_t)value))
            s_voices[i].paused = false;
    }
}

static void ut_audio_pause_all(AudioSystem *base)
{
    (void)base;
    s_all_paused = true;
    ut_audio_output_pause(true);
}

static void ut_audio_resume_all(AudioSystem *base)
{
    (void)base;
    s_all_paused = false;
    ut_audio_output_pause(false);
}

static void set_voice_gain(struct ut_voice *v, float gain, uint32_t ms)
{
    int32_t target;
    int frames;
    int32_t step;

    if (gain < 0.0f)
        gain = 0.0f;
    if (gain > 1.0f)
        gain = 1.0f;
    target = (int32_t)(gain * 65536.0f);
    if (ms == 0)
    {
        v->gain = v->gain_target = target;
        v->fade_left = 0;
        return;
    }
    frames = (int)((int64_t)ms * UT_RATE / 1000);
    if (frames <= 0)
    {
        v->gain = v->gain_target = target;
        v->fade_left = 0;
        return;
    }
    v->gain_target = target;
    v->fade_left = frames;
    step = (target - v->gain) / frames;
    if (step == 0)
        step = target > v->gain ? 1 : (target < v->gain ? -1 : 0);
    v->gain_step = step;
}

static void ut_audio_set_gain(AudioSystem *base, int32_t value, float gain,
                              uint32_t ms)
{
    int i;

    (void)base;
    if (is_sound_index(value))
    {
        if (gain < 0.0f)
            gain = 0.0f;
        if (gain > 1.0f)
            gain = 1.0f;
        s_audio->sound_gain[value] = (int32_t)(gain * 65536.0f);
        for (i = 0; i < UT_VOICES; i++)
        {
            if (s_voices[i].active && s_voices[i].sound_index == value)
                set_voice_gain(&s_voices[i], gain, ms);
        }
        return;
    }
    for (i = 0; i < UT_VOICES; i++)
    {
        if (s_voices[i].active && s_voices[i].id == (uint32_t)value)
            set_voice_gain(&s_voices[i], gain, ms);
    }
}

static float ut_audio_get_gain(AudioSystem *base, int32_t value)
{
    struct ut_voice *v;
    int i;

    (void)base;
    if (is_sound_index(value))
    {
        for (i = 0; i < UT_VOICES; i++)
        {
            if (s_voices[i].active && s_voices[i].sound_index == value)
                return (float)s_voices[i].gain / 65536.0f;
        }
        return s_audio->sound_gain ? (float)s_audio->sound_gain[value] /
                                         65536.0f : 1.0f;
    }
    v = find_instance(value);
    return v ? (float)v->gain / 65536.0f : 1.0f;
}

static void ut_audio_set_pitch(AudioSystem *base, int32_t value, float pitch)
{
    int i;

    (void)base;
    if (pitch < 0.05f)
        pitch = 0.05f;
    if (pitch > 4.0f)
        pitch = 4.0f;
    for (i = 0; i < UT_VOICES; i++)
    {
        struct ut_voice *v = &s_voices[i];

        if (!v->active)
            continue;
        if ((is_sound_index(value) && v->sound_index == value) ||
            (!is_sound_index(value) && v->id == (uint32_t)value))
        {
            v->user_pitch = pitch;
            voice_update_step(v);
        }
    }
}

static float ut_audio_get_pitch(AudioSystem *base, int32_t value)
{
    struct ut_voice *v;

    (void)base;
    if (is_sound_index(value))
    {
        int i;

        for (i = 0; i < UT_VOICES; i++)
        {
            if (s_voices[i].active && s_voices[i].sound_index == value)
                return s_voices[i].user_pitch;
        }
        return 1.0f;
    }
    v = find_instance(value);
    return v ? v->user_pitch : 1.0f;
}

static float ut_audio_get_position(AudioSystem *base, int32_t value)
{
    struct ut_voice *v;

    (void)base;
    if (!voice_for_value(value, &v) || v->src_rate <= 0)
        return 0.0f;
    return (float)v->src_frames / (float)v->src_rate;
}

static void ut_audio_set_position(AudioSystem *base, int32_t value,
                                  float seconds)
{
    int i;

    (void)base;
    if (seconds < 0.0f)
        seconds = 0.0f;
    for (i = 0; i < UT_VOICES; i++)
    {
        struct ut_voice *v = &s_voices[i];

        if (!v->active)
            continue;
        if ((is_sound_index(value) && v->sound_index == value) ||
            (!is_sound_index(value) && v->id == (uint32_t)value))
            voice_seek(v, (int64_t)(seconds * (float)v->src_rate));
    }
}

static float ut_audio_get_length(AudioSystem *base, int32_t value)
{
    struct ut_voice *v;

    (void)base;
    if (!voice_for_value(value, &v) || v->src_rate <= 0 ||
        v->src_total_frames < 0)
        return 0.0f;
    return (float)v->src_total_frames / (float)v->src_rate;
}

static void ut_audio_set_master(AudioSystem *base, float gain)
{
    (void)base;
    if (gain < 0.0f)
        gain = 0.0f;
    if (gain > 1.0f)
        gain = 1.0f;
    s_master_gain = (int32_t)(gain * 65536.0f);
}

static void ut_audio_set_master_listener(AudioSystem *base, float gain,
                                         int32_t listener)
{
    (void)listener;
    ut_audio_set_master(base, gain);
}

static void ut_audio_set_channel_count(AudioSystem *base, int32_t count)
{
    (void)base;
    (void)count;
}

static void ut_audio_group_load(AudioSystem *base, int32_t group)
{
    (void)base;
    (void)group;
}

static bool ut_audio_group_loaded(AudioSystem *base, int32_t group)
{
    (void)base;
    (void)group;
    return true;
}

static int32_t ut_audio_create_stream(AudioSystem *base, const char *filename)
{
    int i;

    (void)base;
    if (!filename || !filename[0])
        return -1;
    for (i = 0; i < UT_STREAM_SLOTS; i++)
    {
        if (!s_audio->streams[i].used)
        {
            size_t len = strlen(filename) + 1;

            s_audio->streams[i].name = ut_audio_mem_alloc(len);
            if (!s_audio->streams[i].name)
                return -1;
            memcpy(s_audio->streams[i].name, filename, len);
            s_audio->streams[i].used = true;
            return UT_STREAM_BASE + i;
        }
    }
    return -1;
}

static bool ut_audio_destroy_stream(AudioSystem *base, int32_t stream)
{
    int i;
    int slot;

    (void)base;
    slot = stream - UT_STREAM_BASE;
    if (slot < 0 || slot >= UT_STREAM_SLOTS || !s_audio->streams[slot].used)
        return false;
    for (i = 0; i < UT_VOICES; i++)
    {
        if (s_voices[i].active && s_voices[i].sound_index == stream)
            voice_stop(&s_voices[i]);
    }
    ut_audio_mem_free(s_audio->streams[slot].name);
    s_audio->streams[slot].name = NULL;
    s_audio->streams[slot].used = false;
    return true;
}

void ut_audio_get_stats(struct ut_audio_stats *stats)
{
    if (!stats)
        return;
    stats->frames_mixed = s_frames_mixed;
    stats->decoded_frames = s_decoded_frames;
    stats->decode_us = s_decode_us;
    stats->underruns = s_underruns;
    stats->dropped_frames = s_dropped_frames;
    stats->mem_used = ut_audio_mem_used();
    stats->mem_peak = ut_audio_mem_peak();
    stats->max_voices = s_max_voices;
}

#ifdef SIMULATOR
void ut_audio_bench(const char *dir, const char *const *files,
                    const float *pitches, int count, int seconds)
{
    int16_t block[UT_BLOCK_FRAMES * 2];
    uint64_t start, total_us, target, mixed;
    uint32_t hash = 2166136261u;
    int i;

    if (!dir || !files || count <= 0 || seconds <= 0)
        return;
    if (count > UT_VOICES)
        count = UT_VOICES;

    ut_log("UNDERTALE: audio bench start, dir %s\n", dir);
    snprintf(s_dir, sizeof(s_dir), "%s", dir);
    for (i = 0; i < UT_VOICES; i++)
        voice_stop(&s_voices[i]);
    queue_reset();
    s_decode_us = 0;
    s_decoded_frames = 0;
    s_frames_mixed = 0;
    s_underruns = 0;
    s_dropped_frames = 0;

    for (i = 0; i < count; i++)
    {
        struct ut_voice *v = voice_alloc(0);

        ut_log("UNDERTALE: audio bench opening %s\n", files[i]);
        if (!voice_open_stream(v, files[i]))
        {
            ut_log("UNDERTALE: audio bench cannot open %s\n", files[i]);
            voice_stop(v);
            continue;
        }
        v->sound_index = -1;
        v->priority = 0;
        v->loop = true;
        v->serial = ++s_serial;
        v->id = next_instance_id();
        v->base_gain = UT_GAIN_ONE;
        v->asset_pitch = 1.0f;
        v->user_pitch = pitches ? pitches[i] : 1.0f;
        v->gain = v->gain_target = UT_GAIN_ONE;
        v->fade_left = 0;
        v->src_frames = 0;
        v->ended = false;
        voice_update_step(v);
        v->active = true;
        ut_log("UNDERTALE: audio bench voice %d: %s, %d Hz, %d ch, "
               "%.2fx\n", i, files[i], (int)v->src_rate,
               (int)v->src_channels, (double)v->user_pitch);
    }

    start = ut_now_us();
    mixed = 0;
    target = (uint64_t)seconds * UT_RATE;
    while (mixed < target)
    {
        int n = (int)(target - mixed);

        if (n > UT_BLOCK_FRAMES)
            n = UT_BLOCK_FRAMES;
        mix_frames(block, n);
        mixed += (uint64_t)n;
        for (i = 0; i < n * 2; i++)
            hash = (hash ^ (uint16_t)block[i]) * 16777619u;
    }
    total_us = ut_now_us() - start;

    ut_log("UNDERTALE: audio bench %llu frames in %llu us: "
           "total %llu us/s, decode %llu us/s, mix %llu us/s, "
           "decoded %llu, hash %08x\n",
           (unsigned long long)mixed, (unsigned long long)total_us,
           (unsigned long long)(total_us / (uint64_t)seconds),
           (unsigned long long)(s_decode_us / (uint64_t)seconds),
           (unsigned long long)((total_us - s_decode_us) /
                                (uint64_t)seconds),
           (unsigned long long)s_decoded_frames, (unsigned)hash);

    for (i = 0; i < UT_VOICES; i++)
        voice_stop(&s_voices[i]);
}
#endif /* SIMULATOR */

static AudioSystemVtable ut_audio_vtable;

AudioSystem *ut_audio_create(void)
{
    struct ut_audio *a;

    ut_audio_mem_reset();
    /* A cache left by an engine that did not shut down is in a heap since
     * discarded: forgotten, not freed. */
    memset(s_sound_cache, 0, sizeof(s_sound_cache));
    s_sound_cache_bytes = 0;
    memset(s_pcm, 0, sizeof(s_pcm));
    s_pcm_bytes = 0;
    a = ut_audio_mem_calloc(1, sizeof(*a));
    if (!a)
        return NULL;

    ut_audio_vtable.init = ut_audio_init;
    ut_audio_vtable.destroy = ut_audio_destroy;
    ut_audio_vtable.update = ut_audio_update;
    ut_audio_vtable.playSound = play_sound;
    ut_audio_vtable.stopSound = ut_audio_stop_sound;
    ut_audio_vtable.stopAll = ut_audio_stop_all;
    ut_audio_vtable.isPlaying = ut_audio_is_playing;
    ut_audio_vtable.pauseSound = ut_audio_pause_sound;
    ut_audio_vtable.resumeSound = ut_audio_resume_sound;
    ut_audio_vtable.pauseAll = ut_audio_pause_all;
    ut_audio_vtable.resumeAll = ut_audio_resume_all;
    ut_audio_vtable.suspend = ut_audio_pause_all;
    ut_audio_vtable.resume = ut_audio_resume_all;
    ut_audio_vtable.setSoundGain = ut_audio_set_gain;
    ut_audio_vtable.getSoundGain = ut_audio_get_gain;
    ut_audio_vtable.setSoundPitch = ut_audio_set_pitch;
    ut_audio_vtable.getSoundPitch = ut_audio_get_pitch;
    ut_audio_vtable.getTrackPosition = ut_audio_get_position;
    ut_audio_vtable.setTrackPosition = ut_audio_set_position;
    ut_audio_vtable.getSoundLength = ut_audio_get_length;
    ut_audio_vtable.setMasterGain = ut_audio_set_master;
    ut_audio_vtable.setMasterGainForListener = ut_audio_set_master_listener;
    ut_audio_vtable.setChannelCount = ut_audio_set_channel_count;
    ut_audio_vtable.groupLoad = ut_audio_group_load;
    ut_audio_vtable.groupIsLoaded = ut_audio_group_loaded;
    ut_audio_vtable.createStream = ut_audio_create_stream;
    ut_audio_vtable.destroyStream = ut_audio_destroy_stream;
    a->base.vtable = &ut_audio_vtable;
    return &a->base;
}
