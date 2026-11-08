/***************************************************************************
 * PFor: a 180.9M-parameter ternary mixture-of-experts language model
 * (github.com/cyfrit/p-for-llm, MIT). Runs the published LLMCRAFT v2
 * artifact unchanged; the per-token PLE table stays on disk and is read one
 * 423-byte row per token through the caller's reader.
 *
 * Portable C with no Rockbox dependency, so the host test harness builds the
 * same file.
 ***************************************************************************/
#ifndef PFOR_H
#define PFOR_H

#include <stddef.h>
#include <stdint.h>

#define PFOR_VOCAB      32768
#define PFOR_CONTEXT    1024
#define PFOR_EOS        32753   /* <|endoftext|> */
#define PFOR_IM_END     32755   /* <|im_end|> */
#define PFOR_TOP_K_MAX  64
#define PFOR_STOPPED    (-3)    /* the poll callback asked to stop */

/* Reads bytes at an absolute offset in the artifact file; 0 on success. */
typedef int (*pfor_read_fn)(void *ctx, uint32_t offset, void *dst,
                            uint32_t bytes);

struct pfor_cand
{
    uint32_t token;
    float logit;
};

struct pfor
{
    const uint8_t *index;       /* the fixed-width tensor records */
    const uint8_t *psram;       /* every tensor except the PLE table */
    uint32_t ple_offset;        /* file offset of the PLE table */
    pfor_read_fn read;
    void *ctx;

    int8_t *keys, *values;      /* [layer][position][kv head][head dim] */
    float *key_scales, *value_scales;
    float *rope;                /* [position][pair] cos, sin */

    const uint8_t *tok;         /* LLMTOK01 asset */
    uint32_t tok_byte_ids, tok_offsets, tok_bytes_at, tok_merges;
    uint32_t tok_merge_count;

    /* Called after every layer when set; a nonzero return abandons the
     * step and pfor_step() returns PFOR_STOPPED. */
    int (*poll)(void *ctx);
    void *poll_ctx;

    int position;
    int top_k;
    float temperature;
    uint32_t rng;
};

/* Bytes of working memory pfor_open() needs for an artifact whose header
 * reports psram_bytes; 0 if the header is not a PFor artifact. */
size_t pfor_mem_needed(pfor_read_fn read, void *ctx);

/* Loads the artifact through read into mem. Returns 0 or a negative error. */
int pfor_open(struct pfor *m, pfor_read_fn read, void *ctx,
              void *mem, size_t mem_bytes);

/* Attaches an LLMTOK01 tokenizer already loaded into memory. */
int pfor_tokenizer(struct pfor *m, const void *asset, size_t bytes);

/* Encodes ASCII text, special tokens included, into at most cap tokens.
 * pieces is scratch of at least text_bytes entries. Returns the count or a
 * negative error. */
int pfor_encode(const struct pfor *m, const char *text, size_t text_bytes,
                uint32_t *out, int cap, uint16_t *pieces);

/* The bytes a token decodes to. */
const uint8_t *pfor_piece(const struct pfor *m, uint32_t token, int *len);

/* Runs one token at the current position and advances it. When score is set
 * the next token is sampled into *next. Returns 0, PFOR_STOPPED, or another
 * negative error. A stopped step leaves the position for pfor_reset(). */
int pfor_step(struct pfor *m, uint32_t token, int score, uint32_t *next);

void pfor_reset(struct pfor *m);

#endif /* PFOR_H */
