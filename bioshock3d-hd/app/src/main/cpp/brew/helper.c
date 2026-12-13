/*
 * AEEHelperFuncs table (BREW standard library). The module reads the table
 * pointer from (module_base - 4). Slot numbers were identified from the
 * call sites in the original binary.
 */
#include "rt.h"
#include "brew.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>

#define NSLOTS 128

/* ---------- printf with ATPCS variadic arguments ---------- */

typedef struct { const uint32_t *a; int i; } VArgs;
static uint32_t va_u32(VArgs *v) { return v->a[v->i++]; }
static double va_f64(VArgs *v)
{
    uint64_t lo = v->a[v->i++], hi = v->a[v->i++];
    uint64_t bits = lo | (hi << 32);
    double d;
    memcpy(&d, &bits, 8);
    return d;
}

/* wide == 1: format and arguments are AECHAR strings for %s (BREW WSPRINTF) */
int brew_vformat(char *out, int outsz, const char *fmt, VArgs *v, int wide_args)
{
    int o = 0;
#define PUTC(ch) do { if (o < outsz - 1) out[o] = (char)(ch); o++; } while (0)
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { PUTC(*p); continue; }
        char spec[32];
        int si = 0;
        spec[si++] = '%';
        p++;
        while (*p && strchr("-+ #0", *p) && si < 20) spec[si++] = *p++;
        if (*p == '*') { si += snprintf(spec + si, sizeof spec - si, "%d", (int)va_u32(v)); p++; }
        while (*p >= '0' && *p <= '9' && si < 24) spec[si++] = *p++;
        if (*p == '.') {
            spec[si++] = *p++;
            if (*p == '*') { si += snprintf(spec + si, sizeof spec - si, "%d", (int)va_u32(v)); p++; }
            while (*p >= '0' && *p <= '9' && si < 28) spec[si++] = *p++;
        }
        int lng = 0;
        while (*p == 'l' || *p == 'h') { if (*p == 'l') lng++; p++; }
        char conv = *p;
        if (!conv) break;
        char tmp[512];
        tmp[0] = 0;
        switch (conv) {
        case 'd': case 'i': {
            spec[si++] = 'd'; spec[si] = 0;
            int32_t x = (int32_t)va_u32(v);
            if (lng >= 2) { uint32_t hi = va_u32(v); int64_t y = (int64_t)(((uint64_t)hi << 32) | (uint32_t)x);
                spec[si - 1] = 0; strcat(spec, "lld"); snprintf(tmp, sizeof tmp, spec, (long long)y); }
            else snprintf(tmp, sizeof tmp, spec, x);
            break;
        }
        case 'u': case 'x': case 'X': case 'o': {
            spec[si++] = conv; spec[si] = 0;
            snprintf(tmp, sizeof tmp, spec, (unsigned)va_u32(v));
            break;
        }
        case 'c': spec[si++] = 'c'; spec[si] = 0; snprintf(tmp, sizeof tmp, spec, (int)va_u32(v)); break;
        case 'p': snprintf(tmp, sizeof tmp, "%08x", va_u32(v)); break;
        case 'f': case 'g': case 'e': case 'F': case 'G': case 'E':
            spec[si++] = conv; spec[si] = 0; snprintf(tmp, sizeof tmp, spec, va_f64(v)); break;
        case 's': {
            uint32_t s = va_u32(v);
            char sbuf[512];
            if (!s) strcpy(sbuf, "(null)");
            else if (wide_args) {
                int k = 0;
                for (; k < 511 && rd16(s + k * 2); k++) sbuf[k] = (char)rd16(s + k * 2);
                sbuf[k] = 0;
            } else {
                strncpy(sbuf, (const char *)H(s), 511); sbuf[511] = 0;
            }
            spec[si++] = 's'; spec[si] = 0;
            snprintf(tmp, sizeof tmp, spec, sbuf);
            break;
        }
        case '%': strcpy(tmp, "%"); break;
        default: tmp[0] = conv; tmp[1] = 0; break;
        }
        for (char *t = tmp; *t; t++) PUTC(*t);
    }
    if (outsz > 0) out[o < outsz ? o : outsz - 1] = 0;
#undef PUTC
    return o;
}

/* ---------- helpers ---------- */

/* The original code contains at least one bug that passes string *contents*
 * as a pointer (harmless on the phone, which had no memory protection).
 * String helpers therefore treat obviously invalid pointers as empty strings. */
#define BADPTR(p) ((uint32_t)(p) < 0x01000000u)
static const char *SP(uint32_t p) { return BADPTR(p) ? "" : (const char *)H(p); }

static uint64_t h_memmove(uint32_t *a) { memmove(H(a[0]), H(a[1]), a[2]); return RET(a[0]); }
static uint64_t h_memset(uint32_t *a) { memset(H(a[0]), (int)a[1], a[2]); return RET(a[0]); }
static uint64_t h_strcpy(uint32_t *a) { if (!BADPTR(a[0])) strcpy((char *)H(a[0]), SP(a[1])); return RET(a[0]); }
static uint64_t h_strcat(uint32_t *a) { if (!BADPTR(a[0])) strcat((char *)H(a[0]), SP(a[1])); return RET(a[0]); }
static uint64_t h_strcmp(uint32_t *a) { if (BADPTR(a[0]) || BADPTR(a[1])) return RET(1); return RET(strcmp(SP(a[0]), SP(a[1]))); }
static uint64_t h_strlen(uint32_t *a) { return RET(strlen(SP(a[0]))); }
static uint64_t h_strchr(uint32_t *a) { if (BADPTR(a[0])) return 0; char *r = strchr((char *)H(a[0]), (int)a[1]); return RET(G(r)); }
static uint64_t h_strrchr(uint32_t *a) { if (BADPTR(a[0])) return 0; char *r = strrchr((char *)H(a[0]), (int)a[1]); return RET(G(r)); }
static uint64_t h_sprintf(uint32_t *a)
{
    VArgs v = { a, 2 };
    char buf[2048];
    int n = brew_vformat(buf, sizeof buf, (const char *)H(a[1]), &v, 0);
    strcpy((char *)H(a[0]), buf);
    return RET(n);
}
static uint64_t h_wstrcpy(uint32_t *a)
{
    uint32_t d = a[0], s = a[1];
    uint16_t ch;
    do { ch = rd16(s); wr16(d, ch); s += 2; d += 2; } while (ch);
    return RET(a[0]);
}
static uint64_t h_wstrcat(uint32_t *a)
{
    uint32_t d = a[0];
    while (rd16(d)) d += 2;
    uint32_t b[2] = { d, a[1] };
    h_wstrcpy(b);
    return RET(a[0]);
}
static uint64_t h_wstrcmp(uint32_t *a)
{
    uint32_t x = a[0], y = a[1];
    for (;;) {
        int cx = rd16(x), cy = rd16(y);
        if (cx != cy) return RET(cx - cy);
        if (!cx) return 0;
        x += 2; y += 2;
    }
}
static uint64_t h_wstrlen(uint32_t *a) { uint32_t n = 0; while (rd16(a[0] + n * 2)) n++; return RET(n); }
static uint64_t h_wsprintf(uint32_t *a)
{
    /* wsprintf(AECHAR *dst, int nSize(bytes), const AECHAR *fmt, ...) */
    char fmt[1024]; int k = 0;
    for (; k < 1023 && rd16(a[2] + k * 2); k++) fmt[k] = (char)rd16(a[2] + k * 2);
    fmt[k] = 0;
    VArgs v = { a, 3 };
    char buf[2048];
    brew_vformat(buf, sizeof buf, fmt, &v, 1);
    int max = (int)a[1] / 2 - 1;
    int i = 0;
    for (; buf[i] && i < max; i++) wr16(a[0] + i * 2, (uint8_t)buf[i]);
    if (max >= 0) wr16(a[0] + i * 2, 0);
    return 0;
}
static uint64_t h_strtowstr(uint32_t *a)
{
    /* AECHAR *STRTOWSTR(const char *psz, AECHAR *pDest, int nSize(bytes)) */
    const uint8_t *s = (const uint8_t *)H(a[0]);
    int max = (int)a[2] / 2 - 1;
    int i = 0;
    if (a[1] && max >= 0) {
        for (; s[i] && i < max; i++) wr16(a[1] + i * 2, s[i]);
        wr16(a[1] + i * 2, 0);
    }
    return RET(a[1]);
}
static uint64_t h_wstrtostr(uint32_t *a)
{
    int max = (int)a[2] - 1;
    int i = 0;
    if (a[1] && max >= 0) {
        for (; rd16(a[0] + i * 2) && i < max; i++) U8(a[1] + i) = (uint8_t)rd16(a[0] + i * 2);
        U8(a[1] + i) = 0;
    }
    return RET(a[1]);
}
static uint64_t h_malloc(uint32_t *a) { return RET(G(gmalloc(a[0]))); }
static uint64_t h_free(uint32_t *a) { gfree(H(a[0])); return 0; }
static uint64_t h_realloc(uint32_t *a) { return RET(G(grealloc(H(a[0]), a[1]))); }
static uint64_t h_dbgprintf(uint32_t *a)
{
    VArgs v = { a, 1 };
    char buf[1024];
    brew_vformat(buf, sizeof buf, (const char *)H(a[0]), &v, 0);
    if (rt_verbose) LOG("[game] %s", buf);
    return 0;
}
/* Slot 36 is ATOI (the game converts level script parameters with it).
 * It was first mistaken for DBGPRINTF, which returned 0 for every conversion. */
static uint64_t h_atoi(uint32_t *a)
{
    if (BADPTR(a[0])) return 0;
    return RET((uint32_t)atoi((const char *)H(a[0])));
}
static uint64_t h_dbg39(uint32_t *a)
{
    (void)a;
    return 0;
}

/* f_op(double v1, double v2, int type): ATPCS passes doubles as word pairs */
static double argd(uint32_t *a, int i)
{
    uint64_t b = (uint64_t)a[i] | ((uint64_t)a[i + 1] << 32);
    double d;
    memcpy(&d, &b, 8);
    return d;
}
static uint64_t retd(double d) { uint64_t b; memcpy(&b, &d, 8); return b; }
static uint64_t h_fop(uint32_t *a)
{
    double x = argd(a, 0), y = argd(a, 2);
    uint32_t t = a[4];
    double r;
    switch (t) {
    case 9: r = pow(x, y); break;
    default:
        LOG("f_op type %u unknown (%f, %f)", t, x, y);
        r = 0;
    }
    return retd(r);
}
static uint64_t h_getrand(uint32_t *a)
{
    for (uint32_t i = 0; i < a[1]; i++) U8(a[0] + i) = (uint8_t)(rand() >> 7);
    return 0;
}
static uint64_t h_gettimems(uint32_t *a)
{
    (void)a;
    /* milliseconds since local midnight, strictly monotonic within a session */
    static int init;
    static uint32_t base_tod, base_up;
    if (!init) {
        time_t t = time(NULL);
        struct tm tmv;
        localtime_r(&t, &tmv);
        base_tod = (uint32_t)(tmv.tm_hour * 3600 + tmv.tm_min * 60 + tmv.tm_sec) * 1000u;
        base_up = plat_time_ms();
        init = 1;
    }
    return RET((base_tod + (plat_time_ms() - base_up)) % 86400000u);
}
static uint64_t h_getuptimems(uint32_t *a) { (void)a; return RET(plat_time_ms()); }
static uint64_t h_getjuliandate(uint32_t *a)
{
    /* GETJULIANDATE(uint32 dwSecs, JulianType *p); dwSecs==0 -> now */
    time_t t;
    if (a[0] == 0) t = time(NULL);
    else t = (time_t)a[0] + 315964800; /* BREW epoch 1980-01-06 */
    struct tm tmv;
    localtime_r(&t, &tmv);
    uint32_t p = a[1];
    if (p) {
        wr16(p + 0, (uint16_t)(tmv.tm_year + 1900));
        wr16(p + 2, (uint16_t)(tmv.tm_mon + 1));
        wr16(p + 4, (uint16_t)tmv.tm_mday);
        wr16(p + 6, (uint16_t)tmv.tm_hour);
        wr16(p + 8, (uint16_t)tmv.tm_min);
        wr16(p + 10, (uint16_t)tmv.tm_sec);
        wr16(p + 12, (uint16_t)tmv.tm_wday);
    }
    return 0;
}
static uint64_t h_getappinstance(uint32_t *a) { (void)a; return RET(brew_app_instance()); }
static uint64_t h_strstr(uint32_t *a)
{
    /* slot 54: STRSTR(haystack, needle) -> pointer to the match or NULL */
    if (BADPTR(a[0]) || BADPTR(a[1])) return 0;
    char *r = strstr((char *)H(a[0]), (const char *)H(a[1]));
    return RET(G(r));
}

uint32_t brew_build_helpers(void)
{
    static const HleSlot slots[] = {
        { 0, h_memmove, "MEMMOVE" },
        { 1, h_memset, "MEMSET" },
        { 2, h_strcpy, "STRCPY" },
        { 3, h_strcat, "STRCAT" },
        { 4, h_strcmp, "STRCMP" },
        { 5, h_strlen, "STRLEN" },
        { 6, h_strchr, "STRCHR" },
        { 7, h_strrchr, "STRRCHR" },
        { 8, h_sprintf, "SPRINTF" },
        { 9, h_wstrcpy, "WSTRCPY" },
        { 10, h_wstrcat, "WSTRCAT" },
        { 11, h_wstrcmp, "WSTRCMP" },
        { 12, h_wstrlen, "WSTRLEN" },
        { 15, h_wsprintf, "WSPRINTF" },
        { 16, h_strtowstr, "STRTOWSTR" },
        { 17, h_wstrtostr, "WSTRTOSTR" },
        { 26, h_malloc, "MALLOC" },
        { 27, h_free, "FREE" },
        { 29, h_realloc, "REALLOC" },
        { 36, h_atoi, "ATOI" },
        { 37, h_fop, "F_OP" },
        { 39, h_dbgprintf, "DBGPRINTF" },
        { 42, h_getrand, "GETRAND" },
        { 43, h_gettimems, "GETTIMEMS" },
        { 44, h_getuptimems, "GETUPTIMEMS" },
        { 46, h_getjuliandate, "GETJULIANDATE" },
        { 48, h_getappinstance, "GETAPPINSTANCE" },
        { 54, h_strstr, "STRSTR" },
        { 0, NULL, NULL }
    };
    return hle_vtbl("Helper", slots, NSLOTS);
}
