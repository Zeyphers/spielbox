/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the small pieces of libc Cinnamon uses that neither
 * the firmware nor the cross toolchain provide. Everything here is inside
 * the localised engine object.
 ****************************************************************************/

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#ifndef SIMULATOR
#include <time.h>
#endif

#include "log.h"

#include "ut_engine.h"
#include "ut_cinnamon_compat.h"

static void ut_vlog(logType type, const char *fmt, va_list va)
{
    char buf[1024];

    (void)type;
    vsnprintf(buf, sizeof(buf), fmt, va);
    ut_log("%s", buf);
}

void logInfo(const char *fmt, ...)
{
    va_list va;

    va_start(va, fmt);
    ut_vlog(LOG_TYPE_NORMAL, fmt, va);
    va_end(va);
}

void vLogInfo(const char *fmt, va_list va)
{
    ut_vlog(LOG_TYPE_NORMAL, fmt, va);
}

void logWarn(const char *fmt, ...)
{
    va_list va;

    va_start(va, fmt);
    ut_vlog(LOG_TYPE_WARNING, fmt, va);
    va_end(va);
}

void vLogWarn(const char *fmt, va_list va)
{
    ut_vlog(LOG_TYPE_WARNING, fmt, va);
}

void logError(const char *fmt, ...)
{
    va_list va;

    va_start(va, fmt);
    ut_vlog(LOG_TYPE_ERROR, fmt, va);
    va_end(va);
}

void vLogError(const char *fmt, va_list va)
{
    ut_vlog(LOG_TYPE_ERROR, fmt, va);
}

void logDebug(const char *fmt, ...)
{
    va_list va;

    va_start(va, fmt);
    ut_vlog(LOG_TYPE_DEBUG, fmt, va);
    va_end(va);
}

void vLogDebug(const char *fmt, va_list va)
{
    ut_vlog(LOG_TYPE_DEBUG, fmt, va);
}

int64_t nowNanos(void)
{
#ifdef SIMULATOR
    /* An unpaced run holds the game clock still: the portrait blink picks
     * its subimage from current_time, so machine load would otherwise change
     * the picture between runs. */
    static int frozen = -1;

    if (frozen < 0)
    {
        const char *s = getenv("UNDERTALE_UNPACED");

        frozen = s && *s && *s != '0';
    }
    if (frozen)
        return 0;
#endif
    return (int64_t)ut_now_us() * 1000;
}

char *strdup(const char *s)
{
    size_t len;
    char *out;

    if (!s)
        return NULL;
    len = strlen(s);
    out = malloc(len + 1);
    if (!out)
        return NULL;
    memcpy(out, s, len + 1);
    return out;
}

char *strtok_r(char *str, const char *delim, char **saveptr)
{
    char *start;
    char *p;

    if (!delim || !saveptr)
        return NULL;
    if (!str)
        str = *saveptr;
    if (!str)
        return NULL;

    start = str + strspn(str, delim);
    if (*start == '\0')
    {
        *saveptr = start;
        return NULL;
    }

    p = start;
    while (*p && !strchr(delim, *p))
        p++;
    if (*p)
    {
        *p = '\0';
        *saveptr = p + 1;
    }
    else
    {
        *saveptr = p;
    }
    return start;
}

size_t strspn(const char *s, const char *accept)
{
    size_t n = 0;

    while (s[n] && strchr(accept, s[n]))
        n++;
    return n;
}

#ifndef SIMULATOR
char *strncat(char *dest, const char *src, size_t n)
{
    char *d = dest + strlen(dest);

    while (n-- && *src)
        *d++ = *src++;
    *d = '\0';
    return dest;
}

/* Words four at a time when both ends share an alignment, as the draw
 * sort's arrays do: each group is read before any of it is written, so an
 * overlap closer than sixteen bytes still copies right. */
void *memmove(void *dest, const void *src, size_t n)
{
    unsigned char *d = dest;
    const unsigned char *s = src;
    bool words = (((uintptr_t)d ^ (uintptr_t)s) & 3) == 0;

    if (d == s || n == 0)
        return dest;
    if (d + n <= s || s + n <= d)
        return memcpy(dest, src, n);
    if (d < s)
    {
        if (words)
        {
            while (n && ((uintptr_t)d & 3))
            {
                *d++ = *s++;
                n--;
            }
            for (; n >= 16; n -= 16, d += 16, s += 16)
            {
                const uint32_t *sw = (const uint32_t *)(const void *)s;
                uint32_t *dw = (uint32_t *)(void *)d;
                uint32_t a = sw[0], b = sw[1], c = sw[2], e = sw[3];

                dw[0] = a; dw[1] = b; dw[2] = c; dw[3] = e;
            }
        }
        while (n--)
            *d++ = *s++;
    }
    else
    {
        d += n;
        s += n;
        if (words)
        {
            while (n && ((uintptr_t)d & 3))
            {
                *--d = *--s;
                n--;
            }
            for (; n >= 16; n -= 16)
            {
                const uint32_t *sw;
                uint32_t *dw;
                uint32_t a, b, c, e;

                d -= 16;
                s -= 16;
                sw = (const uint32_t *)(const void *)s;
                dw = (uint32_t *)(void *)d;
                a = sw[0]; b = sw[1]; c = sw[2]; e = sw[3];
                dw[0] = a; dw[1] = b; dw[2] = c; dw[3] = e;
            }
        }
        while (n--)
            *--d = *--s;
    }
    return dest;
}
#endif /* !SIMULATOR */

#ifndef SIMULATOR
char *getenv(const char *name)
{
    (void)name;
    return NULL;
}
#endif

static int ut_isspace(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
           c == '\f' || c == '\v';
}

static int ut_isdigit(int c)
{
    return c >= '0' && c <= '9';
}

/* MinGW defines strtof inline; only the Windows setup tool builds there. */
#ifndef _WIN32
float strtof(const char *nptr, char **endptr)
{
    const char *p = nptr;
    float value = 0.0f;
    float scale = 1.0f;
    int sign = 1;
    int exp = 0;
    int exp_sign = 1;
    int any = 0;

    while (ut_isspace((unsigned char)*p))
        p++;
    if (*p == '-' || *p == '+')
    {
        if (*p == '-')
            sign = -1;
        p++;
    }
    while (ut_isdigit((unsigned char)*p))
    {
        value = value * 10.0f + (float)(*p - '0');
        p++;
        any = 1;
    }
    if (*p == '.')
    {
        p++;
        while (ut_isdigit((unsigned char)*p))
        {
            scale *= 0.1f;
            value += (float)(*p - '0') * scale;
            p++;
            any = 1;
        }
    }
    if (any && (*p == 'e' || *p == 'E'))
    {
        const char *e = p + 1;

        if (*e == '-' || *e == '+')
        {
            if (*e == '-')
                exp_sign = -1;
            e++;
        }
        if (ut_isdigit((unsigned char)*e))
        {
            while (ut_isdigit((unsigned char)*e))
            {
                exp = exp * 10 + (*e - '0');
                e++;
            }
            p = e;
        }
    }

    while (exp-- > 0)
        value = exp_sign > 0 ? value * 10.0f : value * 0.1f;

    if (endptr)
        *endptr = (char *)(any ? p : nptr);
    return sign * value;
}
#endif

double atof(const char *nptr)
{
    return (double)strtof(nptr, NULL);
}

#ifndef SIMULATOR
double strtod(const char *nptr, char **endptr)
{
    return (double)strtof(nptr, endptr);
}

void *bsearch(const void *key, const void *base, size_t nmemb, size_t size,
              int (*compar)(const void *, const void *))
{
    const unsigned char *p = base;
    size_t lo = 0, hi = nmemb;

    while (lo < hi)
    {
        size_t mid = lo + (hi - lo) / 2;
        const void *item = p + mid * size;
        int c = compar(key, item);

        if (c == 0)
            return (void *)item;
        if (c < 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    return NULL;
}

/* The engine's date builtins only need a monotonic wall clock; UTC is the
 * honest answer when the player has no timezone database. */
time_t time(time_t *t)
{
    time_t now = (time_t)(ut_now_us() / 1000000u);

    if (t)
        *t = now;
    return now;
}

struct tm *localtime(const time_t *timep)
{
    static struct tm out;
    long long t = timep ? (long long)*timep : 0;
    long long days = t / 86400;
    long long secs = t % 86400;
    int z, era, y, m, d;
    unsigned doe, yoe, doy, mp;

    if (secs < 0)
    {
        secs += 86400;
        days--;
    }
    z = (int)(days + 719468);
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = (int)yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    d = (int)(doy - (153 * mp + 2) / 5 + 1);
    m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y += (m <= 2);

    memset(&out, 0, sizeof(out));
    out.tm_sec = (int)(secs % 60);
    out.tm_min = (int)((secs / 60) % 60);
    out.tm_hour = (int)(secs / 3600);
    out.tm_mday = d;
    out.tm_mon = m - 1;
    out.tm_year = y - 1900;
    out.tm_wday = (int)((days + 4) % 7);
    if (out.tm_wday < 0)
        out.tm_wday += 7;
    return &out;
}
#endif /* !SIMULATOR */
