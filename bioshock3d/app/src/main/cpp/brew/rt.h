/*
 * BREW compatibility runtime - common definitions.
 *
 * Guest code (the original BREW .mod) and this runtime share one 32-bit
 * address space: a guest pointer is a host pointer.
 */
#ifndef BREW_RT_H
#define BREW_RT_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- logging ---------- */
void rt_log(const char *fmt, ...);
#define LOG(...) rt_log(__VA_ARGS__)
extern int rt_verbose;

/* ---------- pointers ---------- */
#define H(a)  ((void *)(uintptr_t)(uint32_t)(a))
#define G(p)  ((uint32_t)(uintptr_t)(p))
#define U8(a)  (*(uint8_t *)H(a))
#define U16(a) (*(uint16_t *)H(a))
#define U32(a) (*(uint32_t *)H(a))

static inline uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, H(a), 4); return v; }
static inline void wr32(uint32_t a, uint32_t v) { memcpy(H(a), &v, 4); }
static inline uint16_t rd16(uint32_t a) { uint16_t v; memcpy(&v, H(a), 2); return v; }
static inline void wr16(uint32_t a, uint16_t v) { memcpy(H(a), &v, 2); }

/* ---------- guest memory ---------- */
void *gmalloc(uint32_t size);              /* zero initialised */
void  gfree(void *p);
void *grealloc(void *p, uint32_t size);    /* growth zero initialised */
uint32_t gmalloc_size(void *p);
char *gstrdup(const char *s);

/* ---------- HLE functions ---------- */
typedef uint64_t (*HleFn)(uint32_t *a);    /* a[i] = i-th argument (ATPCS) */
#define RET(x)    ((uint64_t)(uint32_t)(x))
#define RET64(x)  ((uint64_t)(x))

/* register a function, returns guest-callable address */
uint32_t hle_fn(const char *name, HleFn fn);

typedef struct { int slot; HleFn fn; const char *name; } HleSlot;
/* build a vtable with `total` slots; unimplemented slots log "<iface>[n]" */
uint32_t hle_vtbl(const char *iface, const HleSlot *slots, int total);

/* generic interface object: {pvt, refs, user data...} */
typedef struct BObj {
    uint32_t pvt;     /* guest pointer to vtable */
    uint32_t refs;
    uint32_t kind;    /* runtime private */
    uint32_t pad;
} BObj;
void *bobj_new(uint32_t vtbl, uint32_t size, uint32_t kind);

/* ---------- calling guest code ---------- */
uint64_t guest_callv(uint32_t fn, const uint32_t *args, int n);
uint32_t guest_call(uint32_t fn, int n, ...);

/* ---------- runtime ---------- */
enum { RT_MODE_INTERP = 0, RT_MODE_NATIVE = 1 };
extern int rt_mode;
int  rt_init(int mode);
uint64_t rt_dispatch(uint32_t idx, uint32_t *args);
const char *rt_fn_name(uint32_t idx);
uint32_t rt_current_fn(void);
void rt_fatal(const char *fmt, ...);
void rt_fault_install(void);   /* native mode NULL-page emulation */

/* ---------- platform hooks (implemented by the frontend) ---------- */
void plat_present(const uint16_t *pix565, int w, int h, int pitchBytes);
uint32_t plat_time_ms(void);       /* monotonic */
void plat_play_sound(int id, const char *name);  /* unused, kept for compatibility */
/* sound output: name = asset file in assets/snd, volume 0..100 (BREW scale) */
void plat_sound_play(int channel, const char *name, int volume);
void plat_sound_stop(int channel);
void plat_sound_volume(int channel, int volume);

#ifdef __cplusplus
}
#endif
#endif
