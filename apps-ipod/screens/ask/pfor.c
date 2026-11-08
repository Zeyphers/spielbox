/***************************************************************************
 * PFor inference: a C port of the portable path of the reference runtime
 * (runtime/esp32-p4/main/llmm.zig), with its activation quantisation done
 * once per matrix and the dot products in integers, as the P4 kernels do.
 *
 * Parts: artifact records, maths helpers, kernels (rmsnorm, ternary matvec,
 * attention), the layer and token steps, sampling, then the tokenizer.
 *
 * Derived from PFor, Copyright (c) 2026 Cyfrit, under the MIT licence:
 * permission is granted to use, copy, modify and distribute it provided the
 * copyright notice and permission notice are kept with it.
 ***************************************************************************/
#include <string.h>
#include "pfor.h"

#define WIDTH       192
#define LAYERS      12
#define HEADS       6
#define KV_HEADS    2
#define HEAD_DIM    32
#define FFN         512
#define EXPERTS     29
#define PLE_DIM     176
#define RECORDS     2276
#define RECORD_BYTES 32
#define HEADER_BYTES 96
#define PLE_ROW_BYTES ((LAYERS * PLE_DIM + 4) / 5)
#define KV_ELEMS    (PFOR_CONTEXT * KV_HEADS * HEAD_DIM)
#define KV_SCALES   (PFOR_CONTEXT * KV_HEADS)
#define RMS_EPS     0.00001f
#define ATTN_SCALE  0.1767766952966369f

#define TOP_PLE_PROJECTION  1131
#define OUTPUT_NORM         2272
#define TOP_PLE_NORM        2273
#define TOP_PLE_PROJ_NORM   2274
#define TERNARY_SCALES      2275
#define BASE_VOCAB          32753

/* ---- artifact records ---- */

static uint32_t le16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | (le16(p + 2) << 16);
}

/* Offsets in this artifact are below 4 GB, so the high words are ignored. */
static const uint8_t *rec(const struct pfor *m, int id)
{
    return m->index + id * RECORD_BYTES;
}

static const uint8_t *payload(const struct pfor *m, int id)
{
    return m->psram + le32(rec(m, id) + 14);
}

/* ---- maths without libm ---- */

static float half_to_float(uint32_t h)
{
    union { uint32_t u; float f; } v;
    uint32_t sign = (h & 0x8000) << 16, exp = (h >> 10) & 0x1f;
    uint32_t frac = h & 0x3ff;

    if (exp == 0)
    {
        if (frac == 0)
        {
            v.u = sign;
            return v.f;
        }
        exp = 1;
        while (!(frac & 0x400))
        {
            frac <<= 1;
            exp--;
        }
        frac &= 0x3ff;
        v.u = sign | ((exp + 112) << 23) | (frac << 13);
    }
    else if (exp == 31)
        v.u = sign | 0x7f800000 | (frac << 13);
    else
        v.u = sign | ((exp + 112) << 23) | (frac << 13);
    return v.f;
}

static float pf_exp(float x)
{
    union { uint32_t u; float f; } s;
    float k, r, p;
    int n;

    if (x < -87.0f)
        return 0.0f;
    if (x > 88.0f)
        x = 88.0f;
    k = x * 1.44269504f;
    n = (int)(k + (k >= 0.0f ? 0.5f : -0.5f));
    r = x - n * 0.69314718f;
    p = 1.0f + r * (1.0f + r * (0.5f + r * (0.16666667f +
        r * (0.04166667f + r * 0.00833333f))));
    s.u = (uint32_t)(n + 127) << 23;
    return p * s.f;
}

static float pf_rsqrt(float x)
{
    union { uint32_t u; float f; } v;
    v.f = x;
    v.u = 0x5f3759df - (v.u >> 1);
    v.f *= 1.5f - 0.5f * x * v.f * v.f;
    v.f *= 1.5f - 0.5f * x * v.f * v.f;
    v.f *= 1.5f - 0.5f * x * v.f * v.f;
    return v.f;
}

static float pf_tanh(float x)
{
    float e;
    if (x > 10.0f)
        return 1.0f;
    if (x < -10.0f)
        return -1.0f;
    e = pf_exp(2.0f * x);
    return (e - 1.0f) / (e + 1.0f);
}

/* ---- kernels ---- */

static int8_t trits[243][5];

static void rmsnorm(const struct pfor *m, int id, const float *in, float *out,
                    int n)
{
    const uint8_t *w = payload(m, id);
    float sum = 0.0f, inv;
    int i;

    for (i = 0; i < n; i++)
        sum += in[i] * in[i];
    inv = pf_rsqrt(sum / n + RMS_EPS);
    for (i = 0; i < n; i++)
        out[i] = in[i] * inv * half_to_float(le16(w + i * 2));
}

/* Symmetric int8 with one scale per vector, rounding half away from zero. */
static float quantize(const float *in, int8_t *out, int n)
{
    float max = 0.0f, inv;
    int i;

    for (i = 0; i < n; i++)
    {
        float a = in[i] < 0.0f ? -in[i] : in[i];
        if (a > max)
            max = a;
    }
    if (max == 0.0f)
    {
        memset(out, 0, n);
        return 1.0f;
    }
    inv = 127.0f / max;
    for (i = 0; i < n; i++)
    {
        float r = in[i] * inv;
        int q = (int)(r >= 0.0f ? r + 0.5f : r - 0.5f);
        out[i] = q > 127 ? 127 : q < -127 ? -127 : q;
    }
    return max / 127.0f;
}

/* Rows of a Base-3 tensor times an int8 vector. Five trits share a byte and
 * a row need not start on a byte boundary. */
static void matvec(const struct pfor *m, int id, const int8_t *x,
                   float x_scale, float *out, int row0, int rows, int cols)
{
    const uint8_t *p = payload(m, id);
    float scale = x_scale *
        half_to_float(le16(payload(m, TERNARY_SCALES) + le16(rec(m, id) + 4) * 2));
    int r;

    for (r = 0; r < rows; r++)
    {
        int idx = (row0 + r) * cols, b = idx / 5, d = idx % 5, c = 0;
        int32_t acc = 0;

        for (; d && c < cols; c++)
        {
            acc += trits[p[b]][d] * x[c];
            if (++d == 5)
            {
                d = 0;
                b++;
            }
        }
        for (; c + 5 <= cols; c += 5)
        {
            const int8_t *t = trits[p[b++]];
            acc += t[0] * x[c] + t[1] * x[c + 1] + t[2] * x[c + 2] +
                   t[3] * x[c + 3] + t[4] * x[c + 4];
        }
        for (d = 0; c < cols; c++, d++)
            acc += trits[p[b]][d] * x[c];
        out[r] = acc * scale;
    }
}

static float norm_buf[FFN];
static int8_t q_buf[FFN];

/* rmsnorm with the tensor's own weights, then the matvec. */
static void norm_matvec(const struct pfor *m, int w_id, int n_id,
                        const float *in, float *out, int rows, int cols)
{
    rmsnorm(m, n_id, in, norm_buf, cols);
    matvec(m, w_id, q_buf, quantize(norm_buf, q_buf, cols), out, 0, rows,
           cols);
}

static void rope(const struct pfor *m, float *v, int heads, int pos)
{
    const float *t = m->rope + pos * HEAD_DIM;
    int h, i;

    for (h = 0; h < heads; h++, v += HEAD_DIM)
        for (i = 0; i < HEAD_DIM / 2; i++)
        {
            float a = v[2 * i], b = v[2 * i + 1];
            v[2 * i] = a * t[2 * i] - b * t[2 * i + 1];
            v[2 * i + 1] = a * t[2 * i + 1] + b * t[2 * i];
        }
}

/* One pass with a running maximum, so no score array is kept. */
static void attention(const float *q, const int8_t *keys, const float *ks,
                      const int8_t *values, const float *vs, int tokens,
                      float *out)
{
    int h, t, d;

    for (h = 0; h < HEADS; h++)
    {
        float acc[HEAD_DIM] = { 0 }, max = -3.4e38f, norm = 0.0f;
        int kv = h / (HEADS / KV_HEADS);
        const float *qh = q + h * HEAD_DIM;

        for (t = 0; t < tokens; t++)
        {
            int at = (t * KV_HEADS + kv) * HEAD_DIM;
            float score = 0.0f, w, vscale = vs[t * KV_HEADS + kv];
            for (d = 0; d < HEAD_DIM; d++)
                score += qh[d] * keys[at + d];
            score *= ks[t * KV_HEADS + kv] * ATTN_SCALE;
            if (score > max)
            {
                float f = pf_exp(max - score);
                norm *= f;
                for (d = 0; d < HEAD_DIM; d++)
                    acc[d] *= f;
                max = score;
                w = 1.0f;
            }
            else
                w = pf_exp(score - max);
            norm += w;
            w *= vscale;
            for (d = 0; d < HEAD_DIM; d++)
                acc[d] += w * values[at + d];
        }
        for (d = 0; d < HEAD_DIM; d++)
            out[h * HEAD_DIM + d] = acc[d] / norm;
    }
}

/* ---- tensor ids: rank-two tensors in lexical state_dict order ---- */

static int lexical(int layer)
{
    return layer < 2 ? layer : layer < 10 ? layer + 2 : layer - 8;
}

#define BLOCK(l)        (3 + lexical(l) * 94)
#define NORM_BLOCK(l)   (1132 + lexical(l) * 95)
#define ATTN_K  0
#define ATTN_O  1
#define ATTN_Q  2
#define ATTN_V  3
#define EXP_DOWN 0
#define EXP_GATE 1
#define EXP_UP   2
#define EXPERT(l, e, w)      (BLOCK(l) + 4 + (e) + (w) * EXPERTS)
#define EXPERT_NORM(l, e, w) (NORM_BLOCK(l) + 4 + (e) + (w) * EXPERTS)

/* ---- the forward pass ---- */

static float hidden[WIDTH], embedding[WIDTH], query[WIDTH], key[WIDTH];
static float attended[WIDTH], ple_vec[PLE_DIM], ple_gate[PLE_DIM];
static float gate[FFN], up[FFN];
static int8_t embedding_q[WIDTH];
static float embedding_scale;
static uint8_t ple_row[PLE_ROW_BYTES];

static void ple_slice(const struct pfor *m, int layer)
{
    float table_scale = half_to_float(le16(payload(m, TERNARY_SCALES) +
                                           le16(rec(m, 0) + 4) * 2));
    int i;

    matvec(m, TOP_PLE_PROJECTION, embedding_q, embedding_scale, ple_vec,
           layer * PLE_DIM, PLE_DIM, WIDTH);
    for (i = 0; i < PLE_DIM; i++)
        ple_vec[i] *= 0.07216878f;              /* 1 / sqrt(WIDTH) */
    rmsnorm(m, TOP_PLE_PROJ_NORM, ple_vec, ple_vec, PLE_DIM);
    for (i = 0; i < PLE_DIM; i++)
    {
        int idx = layer * PLE_DIM + i;
        float t = trits[ple_row[idx / 5]][idx % 5] * table_scale;
        ple_vec[i] = (ple_vec[i] + t * 13.26649916f) * 0.70710678f;
    }
}

static void layer_step(struct pfor *m, int l, int pos)
{
    int8_t *keys = m->keys + l * KV_ELEMS;
    int8_t *values = m->values + l * KV_ELEMS;
    float *ks = m->key_scales + l * KV_SCALES;
    float *vs = m->value_scales + l * KV_SCALES;
    float logits[EXPERTS], max, sum, best;
    int i, h, expert;

    norm_matvec(m, BLOCK(l) + ATTN_Q, NORM_BLOCK(l) + ATTN_Q, hidden, query,
                WIDTH, WIDTH);
    norm_matvec(m, BLOCK(l) + ATTN_K, NORM_BLOCK(l) + ATTN_K, hidden, key,
                KV_HEADS * HEAD_DIM, WIDTH);
    rope(m, query, HEADS, pos);
    rope(m, key, KV_HEADS, pos);
    for (h = 0; h < KV_HEADS; h++)
        ks[pos * KV_HEADS + h] = quantize(key + h * HEAD_DIM,
            keys + (pos * KV_HEADS + h) * HEAD_DIM, HEAD_DIM);
    norm_matvec(m, BLOCK(l) + ATTN_V, NORM_BLOCK(l) + ATTN_V, hidden, key,
                KV_HEADS * HEAD_DIM, WIDTH);
    for (h = 0; h < KV_HEADS; h++)
        vs[pos * KV_HEADS + h] = quantize(key + h * HEAD_DIM,
            values + (pos * KV_HEADS + h) * HEAD_DIM, HEAD_DIM);

    attention(query, keys, ks, values, vs, pos + 1, attended);
    norm_matvec(m, BLOCK(l) + ATTN_O, NORM_BLOCK(l) + ATTN_O, attended, query,
                WIDTH, WIDTH);
    for (i = 0; i < WIDTH; i++)
        hidden[i] += query[i];

    /* top-1 router: the winner's softmax probability scales its output */
    norm_matvec(m, BLOCK(l) + 91, NORM_BLOCK(l) + 91, hidden, logits,
                EXPERTS, WIDTH);
    max = logits[0];
    expert = 0;
    for (i = 1; i < EXPERTS; i++)
        if (logits[i] > max)
        {
            max = logits[i];
            expert = i;
        }
    sum = 0.0f;
    for (i = 0; i < EXPERTS; i++)
        sum += pf_exp(logits[i] - max);
    best = 1.0f / sum;

    norm_matvec(m, EXPERT(l, expert, EXP_GATE),
                EXPERT_NORM(l, expert, EXP_GATE), hidden, gate, FFN, WIDTH);
    norm_matvec(m, EXPERT(l, expert, EXP_UP),
                EXPERT_NORM(l, expert, EXP_UP), hidden, up, FFN, WIDTH);
    for (i = 0; i < FFN; i++)
        gate[i] = gate[i] / (1.0f + pf_exp(-gate[i])) * up[i];
    norm_matvec(m, EXPERT(l, expert, EXP_DOWN),
                EXPERT_NORM(l, expert, EXP_DOWN), gate, attended, WIDTH, FFN);
    for (i = 0; i < WIDTH; i++)
        hidden[i] += attended[i] * best;

    /* per-layer embedding adapter */
    norm_matvec(m, BLOCK(l) + 92, NORM_BLOCK(l) + 92, hidden, ple_gate,
                PLE_DIM, WIDTH);
    for (i = 0; i < PLE_DIM; i++)
    {
        float x = ple_gate[i];
        float g = 0.5f * x * (1.0f + pf_tanh(0.79788456f *
                                              (x + 0.044715f * x * x * x)));
        ple_gate[i] = g * ple_vec[i];
    }
    norm_matvec(m, BLOCK(l) + 93, NORM_BLOCK(l) + 94, ple_gate, attended,
                WIDTH, PLE_DIM);
    rmsnorm(m, NORM_BLOCK(l) + 93, attended, attended, WIDTH);
    for (i = 0; i < WIDTH; i++)
        hidden[i] += attended[i];
}

static uint32_t next_random(uint32_t *state)
{
    uint32_t v = *state ? *state : 0x6d2b79f5;
    v ^= v << 13;
    v ^= v >> 17;
    v ^= v << 5;
    *state = v;
    return v;
}

static void insert(struct pfor_cand *c, int *count, int cap, uint32_t token,
                   float logit)
{
    int slot;
    if (*count == cap && logit <= c[cap - 1].logit)
        return;
    slot = *count < cap ? (*count)++ : cap - 1;
    for (; slot > 0 && logit > c[slot - 1].logit; slot--)
        c[slot] = c[slot - 1];
    c[slot].token = token;
    c[slot].logit = logit;
}

/* Scores the tied Q8 embedding, keeping only the top k. */
static uint32_t sample(struct pfor *m)
{
    struct pfor_cand cand[PFOR_TOP_K_MAX];
    const int8_t *w = (const int8_t *)payload(m, 1);
    const uint8_t *scales = payload(m, 2);
    int k = m->top_k, count = 0, row, c;
    float x_scale, inv_t, norm, threshold, cum;

    rmsnorm(m, OUTPUT_NORM, hidden, norm_buf, WIDTH);
    x_scale = quantize(norm_buf, q_buf, WIDTH);
    for (row = 0; row < PFOR_VOCAB; row++, w += WIDTH)
    {
        int32_t acc = 0;
        for (c = 0; c < WIDTH; c++)
            acc += w[c] * q_buf[c];
        insert(cand, &count, k, row,
               acc * x_scale * half_to_float(le16(scales + row * 2)));
    }

    if (m->temperature <= 0.0f)
        return cand[0].token;
    inv_t = 1.0f / m->temperature;
    norm = 0.0f;
    for (c = 0; c < count; c++)
        norm += pf_exp((cand[c].logit - cand[0].logit) * inv_t);
    threshold = (next_random(&m->rng) * 2.3283064e-10f) * norm;
    cum = 0.0f;
    for (c = 0; c < count - 1; c++)
    {
        cum += pf_exp((cand[c].logit - cand[0].logit) * inv_t);
        if (threshold < cum)
            break;
    }
    return cand[c].token;
}

int pfor_step(struct pfor *m, uint32_t token, int score, uint32_t *next)
{
    const int8_t *e;
    float scale;
    int i, l;

    if (token >= PFOR_VOCAB || m->position >= PFOR_CONTEXT)
        return -1;
    e = (const int8_t *)payload(m, 1) + token * WIDTH;
    scale = half_to_float(le16(payload(m, 2) + token * 2));
    for (i = 0; i < WIDTH; i++)
        hidden[i] = e[i] * scale;
    rmsnorm(m, TOP_PLE_NORM, hidden, embedding, WIDTH);
    embedding_scale = quantize(embedding, embedding_q, WIDTH);
    if (m->read(m->ctx, m->ple_offset + token * PLE_ROW_BYTES, ple_row,
                PLE_ROW_BYTES))
        return -2;

    for (l = 0; l < LAYERS; l++)
    {
        ple_slice(m, l);
        layer_step(m, l, m->position);
        if (m->poll && m->poll(m->poll_ctx))
            return PFOR_STOPPED;
    }
    m->position++;
    if (score)
        *next = sample(m);
    return 0;
}

void pfor_reset(struct pfor *m)
{
    m->position = 0;
}

/* ---- loading ---- */

static int read_header(pfor_read_fn read, void *ctx, uint8_t *h)
{
    static const uint32_t config[9] = { PFOR_VOCAB, WIDTH, LAYERS, HEADS,
        KV_HEADS, FFN, EXPERTS, PLE_DIM, PFOR_CONTEXT };
    int i;

    if (read(ctx, 0, h, HEADER_BYTES) || memcmp(h, "LLMCRAFT", 8) ||
        le16(h + 8) != 2 || le16(h + 10) != HEADER_BYTES ||
        le32(h + 48) != RECORDS || le32(h + 52) != HEADER_BYTES)
        return -1;
    for (i = 0; i < 9; i++)
        if (le32(h + 12 + i * 4) != config[i])
            return -1;
    return 0;
}

#define ALIGN4(x) (((x) + 3) & ~(size_t)3)
#define FIXED_BYTES (ALIGN4(RECORDS * RECORD_BYTES) + 2 * LAYERS * KV_ELEMS + \
    2 * LAYERS * KV_SCALES * sizeof(float) + \
    PFOR_CONTEXT * HEAD_DIM * sizeof(float))

size_t pfor_mem_needed(pfor_read_fn read, void *ctx)
{
    uint8_t h[HEADER_BYTES];
    if (read_header(read, ctx, h))
        return 0;
    return FIXED_BYTES + ALIGN4(le32(h + 84));
}

int pfor_open(struct pfor *m, pfor_read_fn read, void *ctx, void *mem,
              size_t mem_bytes)
{
    uint8_t h[HEADER_BYTES], *p = mem;
    uint32_t flash_at, psram_at, psram_bytes;
    double fc, fs;
    int i, pos;

    if (read_header(read, ctx, h))
        return -1;
    flash_at = le32(h + 60);
    psram_at = le32(h + 76);
    psram_bytes = le32(h + 84);
    if (mem_bytes < FIXED_BYTES + ALIGN4(psram_bytes))
        return -2;

    memset(m, 0, sizeof(*m));
    m->read = read;
    m->ctx = ctx;
    m->index = p;
    if (read(ctx, HEADER_BYTES, p, RECORDS * RECORD_BYTES))
        return -3;
    p += ALIGN4(RECORDS * RECORD_BYTES);
    m->psram = p;
    if (read(ctx, psram_at, p, psram_bytes))
        return -3;
    p += ALIGN4(psram_bytes);
    m->key_scales = (float *)p;
    p += LAYERS * KV_SCALES * sizeof(float);
    m->value_scales = (float *)p;
    p += LAYERS * KV_SCALES * sizeof(float);
    m->rope = (float *)p;
    p += PFOR_CONTEXT * HEAD_DIM * sizeof(float);
    m->keys = (int8_t *)p;
    p += LAYERS * KV_ELEMS;
    m->values = (int8_t *)p;

    for (i = 0; i < RECORDS; i++)
        if (le16(rec(m, i)) != (uint32_t)i)
            return -4;
    if (rec(m, 0)[2] != 1 || rec(m, 1)[3] != 3)
        return -4;
    m->ple_offset = flash_at + le32(rec(m, 0) + 14);

    for (i = 0; i < 243; i++)
    {
        int v = i, d;
        for (d = 0; d < 5; d++, v /= 3)
            trits[i][d] = v % 3 - 1;
    }

    /* RoPE by rotation: frequency theta^(-2i/32), stepped one position at a
     * time in double so the error stays far below float precision. */
    for (i = 0; i < HEAD_DIM / 2; i++)
    {
        double f = pf_exp(-(2.0f * i / HEAD_DIM) * 9.21034037f), c = 1.0, s = 0.0;
        double f2 = f * f;
        fc = 1.0 - f2 / 2 * (1.0 - f2 / 12 * (1.0 - f2 / 30 * (1.0 - f2 / 56)));
        fs = f * (1.0 - f2 / 6 * (1.0 - f2 / 20 * (1.0 - f2 / 42 *
                 (1.0 - f2 / 72))));
        for (pos = 0; pos < PFOR_CONTEXT; pos++)
        {
            double t;
            m->rope[pos * HEAD_DIM + 2 * i] = (float)c;
            m->rope[pos * HEAD_DIM + 2 * i + 1] = (float)s;
            t = c * fc - s * fs;
            s = s * fc + c * fs;
            c = t;
        }
    }

    m->top_k = 20;
    m->temperature = 0.7f;
    m->rng = 0x6d2b79f5;
    return 0;
}

/* ---- tokenizer: the ASCII specialisation of Qwen's byte-level BPE ---- */

static const char *const specials[] = {
    "<|endoftext|>", "<|im_start|>", "<|im_end|>", "<tool_call>",
    "</tool_call>", "<tool_response>", "</tool_response>", "<|fim_prefix|>",
    "<|fim_middle|>", "<|fim_suffix|>", "<|fim_pad|>", "<|repo_name|>",
    "<|file_sep|>", "<think>", "</think>",
};

int pfor_tokenizer(struct pfor *m, const void *asset, size_t bytes)
{
    const uint8_t *a = asset;

    if (bytes < 64 || memcmp(a, "LLMTOK01", 8) || le16(a + 8) != 1 ||
        le32(a + 12) > bytes || le32(a + 16) != PFOR_VOCAB)
        return -1;
    m->tok = a;
    m->tok_merge_count = le32(a + 20);
    m->tok_byte_ids = le32(a + 24);
    m->tok_offsets = le32(a + 28);
    m->tok_bytes_at = le32(a + 32);
    m->tok_merges = le32(a + 40);
    return 0;
}

const uint8_t *pfor_piece(const struct pfor *m, uint32_t token, int *len)
{
    const uint8_t *o = m->tok + m->tok_offsets + token * 4;
    *len = le32(o + 4) - le32(o);
    return m->tok + m->tok_bytes_at + le32(o);
}

static int is_letter(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static int is_digit(int c)
{
    return c >= '0' && c <= '9';
}

static int is_space(int c)
{
    return c == ' ' || (c >= 0x09 && c <= 0x0d);
}

static int is_newline(int c)
{
    return c == '\r' || c == '\n';
}

static int is_symbol(int c)
{
    return !is_space(c) && !is_letter(c) && !is_digit(c);
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static size_t contraction(const char *t, size_t n, size_t s)
{
    int a, b;
    if (t[s] != '\'' || n - s < 2)
        return 0;
    a = lower(t[s + 1]);
    b = n - s >= 3 ? lower(t[s + 2]) : 0;
    if ((a == 'r' && b == 'e') || (a == 'v' && b == 'e') ||
        (a == 'l' && b == 'l'))
        return 3;
    return (a == 's' || a == 't' || a == 'm' || a == 'd') ? 2 : 0;
}

/* End of the pre-token starting at s, following the reference regex. */
static size_t pretoken_end(const char *t, size_t n, size_t s)
{
    size_t c = contraction(t, n, s);
    if (c)
        return s + c;
    c = s;
    if (is_letter(t[c]))
    {
        while (c < n && is_letter(t[c]))
            c++;
        return c;
    }
    if (!is_newline(t[c]) && !is_digit(t[c]) && c + 1 < n &&
        is_letter(t[c + 1]))
    {
        c += 2;
        while (c < n && is_letter(t[c]))
            c++;
        return c;
    }
    if (is_digit(t[c]))
        return c + 1;
    if (t[c] == ' ' && c + 1 < n && is_symbol(t[c + 1]))
        c++;
    if (is_symbol(t[c]))
    {
        while (c < n && is_symbol(t[c]))
            c++;
        while (c < n && is_newline(t[c]))
            c++;
        return c;
    }
    if (is_space(t[c]))
    {
        c = s;
        while (c < n && is_space(t[c]) && !is_newline(t[c]))
            c++;
        if (c < n && is_newline(t[c]))
        {
            while (c < n && is_newline(t[c]))
                c++;
            return c;
        }
        c = s;
        while (c < n && is_space(t[c]))
            c++;
        return (c > s + 1 && c < n) ? c - 1 : c;
    }
    return s + 1;
}

/* Merge records are sorted by (left, right); returns the rank or 0xffff. */
static uint32_t find_merge(const struct pfor *m, uint32_t l, uint32_t r,
                           uint32_t *result)
{
    uint32_t lo = 0, hi = m->tok_merge_count;
    const uint8_t *base = m->tok + m->tok_merges;

    while (lo < hi)
    {
        uint32_t mid = lo + (hi - lo) / 2;
        uint32_t ml = le16(base + mid * 8), mr = le16(base + mid * 8 + 2);
        if (ml < l || (ml == l && mr < r))
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo >= m->tok_merge_count || le16(base + lo * 8) != l ||
        le16(base + lo * 8 + 2) != r)
        return 0xffff;
    *result = le16(base + lo * 8 + 4);
    return le16(base + lo * 8 + 6);
}

static int special_at(const char *text, size_t n, size_t s)
{
    size_t k, len;
    for (k = 0; k < sizeof(specials) / sizeof(*specials); k++)
    {
        len = strlen(specials[k]);
        if (n - s >= len && !memcmp(text + s, specials[k], len))
            return k;
    }
    return -1;
}

int pfor_encode(const struct pfor *m, const char *text, size_t n,
                uint32_t *out, int cap, uint16_t *pieces)
{
    size_t s = 0, i;
    int count = 0;

    for (i = 0; i < n; i++)
        if ((uint8_t)text[i] >= 0x80)
            return -2;
    while (s < n)
    {
        size_t e, len, limit;
        int special = special_at(text, n, s);

        if (special >= 0)
        {
            if (count >= cap)
                return -3;
            out[count++] = BASE_VOCAB + special;
            s += strlen(specials[special]);
            continue;
        }

        /* Special tokens split the text first, as in the Qwen tokenizer, so
         * a symbol run such as "?<|" never swallows one. */
        for (limit = s + 1; limit < n && special_at(text, n, limit) < 0;
             limit++)
            ;
        e = pretoken_end(text, limit, s);
        len = e - s;
        for (i = 0; i < len; i++)
            pieces[i] = le16(m->tok + m->tok_byte_ids +
                             (uint8_t)text[s + i] * 2);
        while (len > 1)
        {
            uint32_t best_rank = 0xffff, best_result = 0, result, rank;
            size_t best = len;
            for (i = 0; i + 1 < len; i++)
            {
                rank = find_merge(m, pieces[i], pieces[i + 1], &result);
                if (rank < best_rank)
                {
                    best_rank = rank;
                    best_result = result;
                    best = i;
                }
            }
            if (best == len)
                break;
            pieces[best] = best_result;
            memmove(pieces + best + 1, pieces + best + 2,
                    (len - best - 2) * sizeof(*pieces));
            len--;
        }
        if (count + (int)len > cap)
            return -3;
        for (i = 0; i < len; i++)
            out[count++] = pieces[i];
        s = e;
    }
    return count;
}
