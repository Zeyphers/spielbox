#ifndef UT_FASTPATH_H
#define UT_FASTPATH_H

#include <stdbool.h>

#include "vm.h"

/* The native dialogue path runs on every build unless a build forces it
 * off. */
#ifndef UT_FASTPATH
#define UT_FASTPATH 1
#endif

struct Renderer;

void ut_fastpath_init(VMContext *ctx);
bool ut_fastpath_try_execute(VMContext *ctx, int32_t code_index,
                             RValue *result);
void ut_fastpath_after_execute(VMContext *ctx, int32_t code_index,
                               RValue result);
/* Whether code_index is a Step the fast path runs natively for every
 * instance, so the runner can make its calls as one VM_beginNativeRun. */
bool ut_fastpath_is_native_step(int32_t code_index);
#ifdef SIMULATOR
void ut_fastpath_report(void);
struct Instance;
struct Runner;
void ut_fastpath_dust_table(struct Runner *runner, struct Instance *self,
                            int32_t rows, int32_t cols, int32_t wd);
#endif

#ifdef SIMULATOR
bool ut_fastpath_capture_active(void);
bool ut_fastpath_capture_swallow(void);
void ut_fastpath_record_text(struct Renderer *renderer, const char *text,
                             float x, float y, float xscale, float yscale,
                             float angle, float separation);
void ut_fastpath_record_text_color(struct Renderer *renderer,
                                   const char *text, float x, float y,
                                   float xscale, float yscale, float angle,
                                   int32_t c1, int32_t c2, int32_t c3,
                                   int32_t c4, float alpha,
                                   float separation);
void ut_fastpath_record_sprite(struct Renderer *renderer, int32_t tpag,
                               float x, float y, float originx,
                               float originy, float xscale, float yscale,
                               float angle, uint32_t color, float alpha);
#endif

#endif /* UT_FASTPATH_H */
