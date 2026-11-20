#ifndef _BS_UTILS_H_
#define _BS_UTILS_H_

#include "common.h"
#include <stdarg.h>
#include "stdio_compat.h"
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include "string_compat.h"
#include "math_compat.h"

#include "real_type.h"

#include "log.h"

#ifdef PLATFORM_PS2
#include <malloc.h>
#endif

#ifdef _MSC_VER
#define strdup _strdup
#endif

#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 202311L)
    #define TYPEOF(x) typeof(x)
#elif defined(_MSC_VER) && defined(__cplusplus) && __cplusplus >= 201103L
    #define TYPEOF(x) std::remove_reference<decltype(x)>::type
#elif defined(__GNUC__) || defined(__clang__) || \
    (defined(__TINYC__) && __TINYC__ >= 913) || \
    (defined(_MSC_VER) && _MSC_VER >= 1940 && !defined(__cplusplus))
    #define TYPEOF(x) __typeof__(x)
#else
    #define TYPEOF(x) int64_t
#endif

#define forEach(type, item, array, count) \
    for (TYPEOF(count) item##_i_ = 0; item##_i_ < (count); ++item##_i_) \
    for (type* item = &(array)[item##_i_]; item; item = NULL)

#define forEachIndexed(type, item, index, array, count) \
    for (TYPEOF(count) index = 0; index < (count); ++index) \
    for (type* item = &(array)[index]; item; item = NULL)

#define repeat(n, it) for (TYPEOF(n) it = 0; it < (n); ++it)

/* The code entry and bytecode offset the VM last dispatched, so a
 * require() failure names where the interpreted script went wrong. */
extern const char *ut_require_code;
extern unsigned int ut_require_ip;

/* The last VM_executeCode calls, printed by the require() report. */
void ut_vm_exec_ring_dump(void);

static inline void requireLogLocation(void) {
    if (ut_require_code != 0)
        logError("  in %s at offset 0x%X\n", ut_require_code, ut_require_ip);
    ut_vm_exec_ring_dump();
}

#define require(condition) \
    do { \
        if (!(condition)) { \
        logError("Requirement failed at %s:%d\n", __FILE__, __LINE__); \
        requireLogLocation(); \
        abort(); \
    } \
} while (0)

#define requireMessage(condition, message) \
    do { \
        if (!(condition)) { \
        logError("Requirement failed at %s:%d: %s\n", __FILE__, __LINE__, message); \
        requireLogLocation(); \
        abort(); \
	} \
} while (0)

static inline void requireMessageFormatted(const char *file, int line, bool condition, const char *fmt, ...) {
    if (condition)
        return;
    va_list args;
    logError("Requirement failed at %s:%d: ", file, line);
    va_start(args, fmt);
    vLogError(fmt, args);
    va_end(args);
    logError("\n");
    requireLogLocation();
    abort();
}

static inline void* requireNotNullFunction(void* ptr, const char* file, int line, const char* name) {
    if (!ptr) {
        logError("%s:%d: requireNotNull failed: '%s'\n", file, line, name);
        requireLogLocation();
        abort();
    }
    return ptr;
}
#define requireNotNull(ptr) requireNotNullFunction((void*)ptr, __FILE__, __LINE__, #ptr)
#define requireNotNullMessage(ptr, msg) requireNotNullFunction((void*)ptr, __FILE__, __LINE__, msg)

// Safe allocation macros - check for nullptr and abort with file/line info
static inline void *safeMallocFunction(size_t size, const char *file, int line) {
    if (size == 0)
        return nullptr;
    void *ret = malloc(size);
    if (!ret) {
        logError("FATAL: malloc(%zu) failed at %s:%d\n", size, file, line);
        abort();
    }
    return ret;
}
#define safeMalloc(size) safeMallocFunction(size, __FILE__, __LINE__)

static inline void *safeCallocFunction(size_t count, size_t size, const char *file, int line) {
    if (size == 0 || count == 0)
        return nullptr;
    void *ret = calloc(count, size);
    if (!ret) {
        logError("FATAL: calloc(%zu, %zu) failed at %s:%d\n", count, size, file, line);
        abort();
    }
    return ret;
}
#define safeCalloc(count, size) safeCallocFunction(count, size, __FILE__, __LINE__)

static inline void *safeReallocFunction(void *ptr, size_t size, const char *file, int line) {
    if (size == 0) {
        free(ptr);
        return nullptr;
    }
    void *ret = realloc(ptr, size);
    if (!ret) {
        logError("FATAL: realloc(%zu) failed at %s:%d\n", size, file, line);
        abort();
    }
    return ret;
}
#define safeRealloc(ptr, size) safeReallocFunction(ptr, size, __FILE__, __LINE__)

#ifdef PLATFORM_PS2

static inline void *safeMemalignFunction(size_t alignment, size_t size, const char *file, int line) {
    if (size == 0)
        return nullptr;
    void *ret = memalign(alignment, size);
    if (!ret) {
        logError("FATAL: memalign(%zu, %zu) failed at %s:%d\n", alignment, size, file, line);
        abort();
    }
    return ret;
}
#define safeMemalign(alignment, size) safeMemalignFunction(alignment, size, __FILE__, __LINE__)

#endif

// Reads exactly n bytes or aborts with the "pathForError" that caused the error.
static inline void safeFreadFunction(void *dst, size_t n, FILE *read_file, const char *pathForError, const char *file, int line) {
    if (fread(dst, 1, n, read_file) != n) {
        logError("FATAL: failed to read %zu bytes from %s at %s:%d\n", n, pathForError, file, line);
        abort();
    }
}
#define safeFread(dst, n, file, pathForError) safeFreadFunction(dst, n, file, pathForError, __FILE__, __LINE__)

static inline char *safeStrdupFunction(const char *str, const char *file, int line) {
    char *ret = strdup(str);
    if (!ret) {
        logError("FATAL: strdup() failed at %s:%d\n", file, line);
        abort();
    }
    return ret;
}
#define safeStrdup(str) safeStrdupFunction(str, __FILE__, __LINE__)

#define ZERO_STRUCT(s) memset(&(s), 0, sizeof(s))

// Truncates to 6 decimal places, matching the HTML5 runner's ClampFloat
static inline GMLReal clampFloat(GMLReal f) {
#ifdef USE_FLOAT_REALS
    /* Below 2048 in size, trunc(f * 1e6) from the float's bits: the
     * mantissa times 1e6 is exact in 64 bits, and the float divide gives
     * the double expression's result for every such float (checked
     * exhaustively). The player has no FPU, so this skips three software
     * double operations. */
    union { float f; uint32_t u; } b = { f };
    uint32_t mag = b.u & 0x7FFFFFFFu;

    if (mag < 0x45000000u) {
        uint32_t e = mag >> 23;
        uint32_t m = (mag & 0x7FFFFFu) | (e ? 0x800000u : 0);
        int32_t s = 150 - (int32_t) (e ? e : 1);
        uint64_t p = (uint64_t) m * 1000000u;
        uint32_t q = s >= 64 ? 0 : (uint32_t) (p >> s);

        return (GMLReal) ((b.u >> 31) ? -(int32_t) q : (int32_t) q) /
               1000000.0f;
    }
#endif
    return ((GMLReal) ((int64_t) (f * 1000000.0))) / 1000000.0;
}

/* Comparisons of a real with zero and with another real, from the float's
 * bits on the player, where each float compare is a library call. Each
 * gives the C comparison's answer for every float: NaN compares false,
 * and -0 equals +0. */
#ifdef USE_FLOAT_REALS
static inline uint32_t realBits(GMLReal v) {
    union { float f; uint32_t u; } b = { v };
    return b.u;
}

/* v != 0 */
static inline bool realNonzero(GMLReal v) {
    return (realBits(v) & 0x7FFFFFFFu) != 0;
}

/* v > 0 */
static inline bool realPositive(GMLReal v) {
    uint32_t u = realBits(v);
    return u != 0 && u <= 0x7F800000u;
}

/* v < 0 */
static inline bool realNegative(GMLReal v) {
    uint32_t u = realBits(v);
    return u > 0x80000000u && u <= 0xFF800000u;
}

/* a < b: the bits mapped to integers in the floats' order. */
static inline bool realLess(GMLReal a, GMLReal b) {
    uint32_t ua = realBits(a), ub = realBits(b);
    int32_t ka, kb;

    if ((ua & 0x7FFFFFFFu) > 0x7F800000u || (ub & 0x7FFFFFFFu) > 0x7F800000u)
        return false;
    ka = (ua >> 31) ? -(int32_t) (ua & 0x7FFFFFFFu) : (int32_t) ua;
    kb = (ub >> 31) ? -(int32_t) (ub & 0x7FFFFFFFu) : (int32_t) ub;
    return ka < kb;
}

/* (GMLReal) n for a count below 2^24, which a float holds exactly: built
 * from the bits, with no library conversion. */
static inline GMLReal realFromCount(uint32_t n) {
    union { float f; uint32_t u; } b;
    int32_t e;

    if (n == 0) return 0.0f;
    if (n >= (1u << 24)) return (GMLReal) n;
    e = 31 - __builtin_clz(n);
    b.u = ((uint32_t) (e + 127) << 23) | ((n << (23 - e)) & 0x7FFFFFu);
    return b.f;
}

/* a <= b */
static inline bool realLessOrEqual(GMLReal a, GMLReal b) {
    uint32_t ua = realBits(a), ub = realBits(b);
    int32_t ka, kb;

    if ((ua & 0x7FFFFFFFu) > 0x7F800000u || (ub & 0x7FFFFFFFu) > 0x7F800000u)
        return false;
    ka = (ua >> 31) ? -(int32_t) (ua & 0x7FFFFFFFu) : (int32_t) ua;
    kb = (ub >> 31) ? -(int32_t) (ub & 0x7FFFFFFFu) : (int32_t) ub;
    return ka <= kb;
}
#else
static inline bool realNonzero(GMLReal v) { return v != 0.0; }
static inline bool realPositive(GMLReal v) { return v > 0.0; }
static inline bool realNegative(GMLReal v) { return v < 0.0; }
static inline bool realLess(GMLReal a, GMLReal b) { return a < b; }
static inline bool realLessOrEqual(GMLReal a, GMLReal b) { return a <= b; }
static inline GMLReal realFromCount(uint32_t n) { return (GMLReal) n; }
#endif

#define BGR_B(c) (((c) >> 16) & 0xFF)
#define BGR_G(c) (((c) >>  8) & 0xFF)
#define BGR_R(c) (((c) >>  0) & 0xFF)
#define BGR_A(c) (((c) >> 24) & 0xFF)

// Mixes 2 colors with a blend factor
static inline int32_t Color_lerp(int32_t color1, int32_t color2, float blending) {
    int32_t r1 = BGR_R(color1), g1 = BGR_G(color1), b1 = BGR_B(color1);
    int32_t r2 = BGR_R(color2), g2 = BGR_G(color2), b2 = BGR_B(color2);
    float inv = 1.0f - blending;
    // Rounded, not truncated: merge_color(c_black, c_white, 0.5) is 0x808080 in GameMaker, while
    // truncation gave 0x7F7F7F -- every half-and-half blend came out one step dark per channel.
    // (Not to be confused with vertex alpha in floatToUnormByte, where the runtime does truncate.)
    int32_t r = (int32_t)((float) r2 * blending + (float) r1 * inv + 0.5f) & 0xFF;
    int32_t g = (int32_t)((float) g2 * blending + (float) g1 * inv + 0.5f) & 0xFF;
    int32_t b = (int32_t)((float) b2 * blending + (float) b1 * inv + 0.5f) & 0xFF;
    return r | (g << 8) | (b << 16);
}

#define shcopyFromTo(src, dst)                        \
do {                                        \
(dst) = NULL;                           \
for (int i = 0; i < shlen(src); i++)    \
shput((dst), (src)[i].key, (src)[i].value); \
} while (0)

typedef struct {
    char* key;
    bool value;
} StringBooleanEntry;

#endif /* _BS_UTILS_H_ */
