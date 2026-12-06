/* The setup tool's heap: the system allocator. ut_heap.c replaces malloc for
 * the whole program, which on Windows includes the C runtime's own start-up
 * allocations made before main can set a pool up. */
#include <stdbool.h>
#include <stddef.h>
#include "ut_engine.h"

static size_t s_limit;

bool ut_heap_init(void *pool, size_t size) { (void)pool; s_limit = size; return true; }
void ut_heap_deinit(void) { }
void ut_heap_stats(size_t *used, size_t *peak, size_t *limit)
{
    if (used) *used = 0;
    if (peak) *peak = 0;
    if (limit) *limit = s_limit;
}
bool ut_heap_oom(void) { return false; }
void ut_heap_clear_oom(void) { }
void ut_heap_set_release_hook(ut_heap_release_fn hook) { (void)hook; }
