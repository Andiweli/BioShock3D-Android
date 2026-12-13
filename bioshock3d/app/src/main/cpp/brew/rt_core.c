/*
 * Core of the BREW compatibility runtime:
 *  - registry of HLE functions (each gets a callable "thunk" address)
 *  - native mode: thunks are real ARM code jumping to rt_native_entry
 *  - interpreter mode: thunk addresses are traps of the ARM interpreter
 */
#include "rt.h"
#include "cpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <sys/mman.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif

int rt_mode = RT_MODE_INTERP;
int rt_verbose = 1;

#define MAX_FN      8192
#define THUNK_SIZE  16
#define IDX_RETURN  0

typedef struct { HleFn fn; const char *name; uint32_t calls; } FnEntry;
static FnEntry g_fn[MAX_FN];
static uint32_t g_nfn = 1;          /* 0 = return trap */
static uint8_t *g_thunks;            /* MAX_FN * THUNK_SIZE */
static uint32_t g_cur_fn;
uint32_t rt_caller_lr;
uint32_t rt_mod_base;
uint32_t rt_mod_end;

Cpu g_cpu;
static uint8_t *g_gstack;
#define GSTACK_SIZE (4u << 20)

void rt_log(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_INFO, "BREW", buf);
#else
    fprintf(stderr, "%s\n", buf);
#endif
}

void rt_fatal(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    rt_log("FATAL: %s", buf);
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_FATAL, "BREW", buf);
#endif
    abort();
}

/* ---------------- memory ---------------- */

/* Test switch (host only): HIGHARENA=1 places all guest memory above 0x80000000
 * like on Android (bump allocator, frees are ignored). */
#if !defined(__ANDROID__)
#include <sys/mman.h>
static uint8_t *g_arena, *g_arena_top, *g_arena_end;
static int g_arena_on = -1;
static void *arena_alloc(size_t n)
{
    if (g_arena_on < 0) {
        g_arena_on = getenv("HIGHARENA") != NULL;
        if (g_arena_on) {
            size_t sz = (size_t)1 << 30;
            g_arena = (uint8_t *)mmap((void *)0xA0000000ul, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (g_arena == MAP_FAILED) { fprintf(stderr, "arena mmap failed\n"); g_arena_on = 0; }
            else { g_arena_top = g_arena; g_arena_end = g_arena + sz; fprintf(stderr, "HIGH ARENA at %p\n", (void *)g_arena); }
        }
    }
    if (!g_arena_on) return NULL;
    n = (n + 15) & ~(size_t)15;
    if (g_arena_top + n > g_arena_end) { fprintf(stderr, "arena full\n"); abort(); }
    void *p = g_arena_top; g_arena_top += n;
    return p;   /* mmap memory is zeroed */
}
#define ARENA_ON (g_arena_on > 0)
#else
static void *arena_alloc(size_t n) { (void)n; return NULL; }
#define ARENA_ON 0
#endif

#define GHDR 8
#define GMAGIC 0xB2E3A110u
uint32_t g_alloc_bytes;
void *gmalloc(uint32_t size)
{
    size &= 0x7fffffffu;               /* ALLOC_NO_ZMEM flag */
    uint8_t *p = (uint8_t *)arena_alloc(size + GHDR);
    if (!p && !ARENA_ON) p = (uint8_t *)calloc(1, size + GHDR);
    if (!p) return NULL;
#if !defined(__arm__)
    if ((uintptr_t)p + size > 0xffffffffu) rt_fatal("gmalloc above 4GB");
#endif
    memcpy(p, &size, 4);
    uint32_t magic = GMAGIC;
    memcpy(p + 4, &magic, 4);
    g_alloc_bytes += size;
    return p + GHDR;
}
static int gvalid(void *q)
{
    uint32_t m;
    if ((uintptr_t)q < 0x01000000u) return 0;
    memcpy(&m, (uint8_t *)q - 4, 4);
    return m == GMAGIC;
}
void gfree(void *q)
{
    if (!q) return;
    if (!gvalid(q)) { if (rt_verbose) LOG("FREE of invalid/already freed block %08x ignored", G(q)); return; }
    uint32_t z = 0;
    memcpy((uint8_t *)q - 4, &z, 4);
    g_alloc_bytes -= gmalloc_size(q);
    if (ARENA_ON) return;
    free((uint8_t *)q - GHDR);
}
uint32_t gmalloc_size(void *q)
{
    uint32_t s;
    if (!q) return 0;
    memcpy(&s, (uint8_t *)q - GHDR, 4);
    return s;
}
void *grealloc(void *q, uint32_t size)
{
    size &= 0x7fffffffu;
    if (!q) return gmalloc(size);
    if (!gvalid(q)) { LOG("REALLOC of invalid block %08x", G(q)); return gmalloc(size); }
    if (!size) { gfree(q); return NULL; }
    uint32_t old = gmalloc_size(q);
    if (ARENA_ON) {
        void *n = gmalloc(size);
        memcpy(n, q, old < size ? old : size);
        gfree(q);
        return n;
    }
    g_alloc_bytes += size - old;
    uint8_t *p = (uint8_t *)realloc((uint8_t *)q - GHDR, size + GHDR);
    if (!p) return NULL;
#if !defined(__arm__)
    if ((uintptr_t)p + size > 0xffffffffu) rt_fatal("grealloc above 4GB");
#endif
    memcpy(p, &size, 4);
    { uint32_t magic = GMAGIC; memcpy(p + 4, &magic, 4); }
    if (size > old) memset(p + GHDR + old, 0, size - old);
    return p + GHDR;
}
char *gstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = (char *)gmalloc((uint32_t)n);
    memcpy(d, s, n);
    return d;
}

void *bobj_new(uint32_t vtbl, uint32_t size, uint32_t kind)
{
    if (size < sizeof(BObj)) size = sizeof(BObj);
    BObj *o = (BObj *)gmalloc(size);
    o->pvt = vtbl;
    o->refs = 1;
    o->kind = kind;
    return o;
}

/* ---------------- registry ---------------- */

static uint32_t thunk_addr(uint32_t idx) { return G(g_thunks) + idx * THUNK_SIZE; }

#if defined(__arm__)
extern void rt_native_entry(void);
extern uint64_t rt_call_native(uint32_t fn, const uint32_t *args, uint32_t n);
static void write_native_thunk(uint32_t idx)
{
    uint32_t *t = (uint32_t *)(g_thunks + idx * THUNK_SIZE);
    /* movw r12, #idx */
    t[0] = 0xE300C000u | ((idx & 0xF000u) << 4) | (idx & 0x0FFFu);
    /* ldr pc, [pc, #-4] */
    t[1] = 0xE51FF004u;
    t[2] = (uint32_t)(uintptr_t)&rt_native_entry;
    t[3] = 0xE1A00000u; /* nop */
    __builtin___clear_cache((char *)t, (char *)(t + 4));
}
#endif

uint32_t hle_fn(const char *name, HleFn fn)
{
    if (g_nfn >= MAX_FN) rt_fatal("too many HLE functions");
    uint32_t idx = g_nfn++;
    g_fn[idx].fn = fn;
    g_fn[idx].name = name;
#if defined(__arm__)
    if (rt_mode == RT_MODE_NATIVE) write_native_thunk(idx);
#endif
    return thunk_addr(idx);
}

const char *rt_fn_name(uint32_t idx) { return idx < g_nfn ? g_fn[idx].name : "?"; }
uint32_t rt_current_fn(void) { return g_cur_fn; }

#ifdef CPU_HISTORY
extern uint32_t cpu_hist[256], cpu_hist_pos;
void rt_dump_history(int n)
{
    char line[1024]; int o = 0;
    for (int i = n; i > 0; i--) {
        uint32_t pc = cpu_hist[(cpu_hist_pos - i) & 255];
        o += snprintf(line + o, sizeof line - o, "%06x ", (pc & ~1u) - rt_mod_base + 0x200);
        if (o > 900) break;
    }
    LOG("  history (file offsets): %s", line);
}
#else
void rt_dump_history(int n) { (void)n; }
#endif

static uint64_t unimpl_stub(uint32_t *a)
{
    LOG("UNIMPLEMENTED %s(%08x, %08x, %08x, %08x) from mod+%06x", rt_fn_name(g_cur_fn), a[0], a[1], a[2], a[3], rt_caller_lr - rt_mod_base);
    if (rt_mode == RT_MODE_INTERP && rt_verbose > 1) rt_dump_history(24);
    return 0;
}

uint32_t hle_vtbl(const char *iface, const HleSlot *slots, int total)
{
    uint32_t *vt = (uint32_t *)gmalloc(total * 4);
    for (int i = 0; i < total; i++) {
        HleFn fn = unimpl_stub;
        const char *nm = NULL;
        for (const HleSlot *s = slots; s && s->fn; s++)
            if (s->slot == i) { fn = s->fn; nm = s->name; }
        char buf[96];
        if (nm) snprintf(buf, sizeof buf, "%s_%s", iface, nm);
        else snprintf(buf, sizeof buf, "%s[%d]", iface, i);
        char *name = (char *)malloc(strlen(buf) + 1);
        strcpy(name, buf);
        vt[i] = hle_fn(name, fn);
    }
    return G(vt);
}

void (*rt_trace_hook)(const char *name, const uint32_t *args);
uint64_t rt_dispatch(uint32_t idx, uint32_t *args)
{
    if (idx == 0 || idx >= g_nfn) rt_fatal("bad HLE index %u", idx);
    uint32_t prev = g_cur_fn;
    g_cur_fn = idx;
    g_fn[idx].calls++;
    if (rt_trace_hook) rt_trace_hook(g_fn[idx].name, args);
    if (rt_verbose >= 3 && strncmp(g_fn[idx].name, "Helper", 6))
        LOG("> %s(%08x, %08x, %08x, %08x)", g_fn[idx].name, args[0], args[1], args[2], args[3]);
    uint64_t r = g_fn[idx].fn(args);
    g_cur_fn = prev;
    return r;
}

/* native entry from assembly */
__attribute__((visibility("hidden"))) uint64_t rt_native_dispatch(uint32_t idx, uint32_t *args);
uint64_t rt_native_dispatch(uint32_t idx, uint32_t *args)
{
    return rt_dispatch(idx, args);
}

/* ---------------- interpreter traps ---------------- */

static void on_trap(Cpu *c, uint32_t addr)
{
    uint32_t idx = (addr - G(g_thunks)) / THUNK_SIZE;
    if (idx == IDX_RETURN) { c->stop = 1; return; }
    /* place r0-r3 directly below the stacked arguments -> contiguous array */
    uint32_t sp = c->r[13];
    uint32_t *a = (uint32_t *)H(sp - 16);
    a[0] = c->r[0]; a[1] = c->r[1]; a[2] = c->r[2]; a[3] = c->r[3];
    /* protect the area while the handler possibly calls back into guest code */
    c->r[13] = sp - 16 - 64;
    rt_caller_lr = c->r[14];
    uint64_t r = rt_dispatch(idx, a);
    c->r[13] = sp;
    c->r[0] = (uint32_t)r;
    c->r[1] = (uint32_t)(r >> 32);
    uint32_t lr = c->r[14];
    c->t = lr & 1;
    c->r[15] = lr & ~1u;
}

static uint64_t guest_call_interp(uint32_t fn, const uint32_t *args, int n)
{
    Cpu saved = g_cpu;
    Cpu *c = &g_cpu;
    uint32_t sp = c->r[13];
    if (sp == 0) sp = G(g_gstack) + GSTACK_SIZE - 256;
    sp &= ~7u;
    int extra = n > 4 ? n - 4 : 0;
    sp -= extra * 4;
    sp &= ~7u;
    for (int i = 0; i < extra; i++) wr32(sp + i * 4, args[4 + i]);
    for (int i = 0; i < 4; i++) c->r[i] = i < n ? args[i] : 0;
    c->r[13] = sp;
    c->r[14] = thunk_addr(IDX_RETURN);
    c->t = fn & 1;
    c->r[15] = fn & ~1u;
    cpu_run(c);
    if (c->stop != 1) rt_fatal("guest execution stopped (%d) at %08x", c->stop, c->r[15]);
    uint64_t r = (uint64_t)c->r[0] | ((uint64_t)c->r[1] << 32);
    uint64_t ic = c->icount;
    *c = saved;
    c->icount = ic;
    return r;
}

uint64_t guest_callv(uint32_t fn, const uint32_t *args, int n)
{
    uint32_t a[16] = {0};
    if (n > 16) rt_fatal("too many args");
    memcpy(a, args, n * 4);
#if defined(__arm__)
    if (rt_mode == RT_MODE_NATIVE) return rt_call_native(fn, a, n < 4 ? 4 : n);
#endif
    return guest_call_interp(fn, a, n);
}

uint32_t guest_call(uint32_t fn, int n, ...)
{
    uint32_t a[16] = {0};
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n && i < 16; i++) a[i] = va_arg(ap, uint32_t);
    va_end(ap);
    return (uint32_t)guest_callv(fn, a, n);
}

int rt_init(int mode)
{
#if !defined(__arm__)
    mode = RT_MODE_INTERP;
#endif
    rt_mode = mode;
    size_t sz = MAX_FN * THUNK_SIZE;
    if (mode == RT_MODE_NATIVE) {
        g_thunks = (uint8_t *)mmap(NULL, sz, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (g_thunks == MAP_FAILED) { LOG("mmap RWX failed"); return -1; }
    } else {
        g_thunks = (uint8_t *)gmalloc((uint32_t)sz);
        g_gstack = (uint8_t *)gmalloc(GSTACK_SIZE);
        cpu_init(&g_cpu);
        cpu_set_trap(G(g_thunks), G(g_thunks) + (uint32_t)sz, on_trap);
    }
    g_fn[0].name = "<return>";
    return 0;
}

void rt_dump_stats(void)
{
    for (uint32_t i = 1; i < g_nfn; i++)
        if (g_fn[i].calls) LOG("  %6u x %s", g_fn[i].calls, g_fn[i].name);
}

void *rt_alloc_code(uint32_t size)
{
    if (rt_mode == RT_MODE_NATIVE) {
        void *p = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        return p == MAP_FAILED ? NULL : p;
    }
    return gmalloc(size);
}

void rt_flush_code(uint32_t start, uint32_t size)
{
#if defined(__arm__)
    __builtin___clear_cache((char *)H(start), (char *)H(start + size));
#else
    (void)start; (void)size;
#endif
}
