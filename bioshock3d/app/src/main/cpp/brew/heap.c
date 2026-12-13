/* IHeap (AEECLSID 0x01001002) */
#include "brew.h"
static uint32_t g_heap_vtbl;
static uint64_t hp_addref(uint32_t *a) { BObj *o = (BObj *)H(a[0]); return RET(++o->refs); }
static uint64_t hp_release(uint32_t *a) { BObj *o = (BObj *)H(a[0]); if (o->refs == 0) return 0; if (--o->refs == 0) return 0; return RET(o->refs); }
static uint64_t hp_malloc(uint32_t *a) { return RET(G(gmalloc(a[1]))); }
static uint64_t hp_free(uint32_t *a) { gfree(H(a[2] ? a[2] : a[1])); return 0; }
static uint64_t hp_realloc(uint32_t *a) { return RET(G(grealloc(H(a[1]), a[2]))); }
static uint64_t hp_checkavail(uint32_t *a) { (void)a; return RET(1); }
extern uint32_t g_alloc_bytes;
static uint64_t hp_getmemstats(uint32_t *a) { (void)a; return RET(g_alloc_bytes); }
uint32_t brew_new_heap(void)
{
    if (!g_heap_vtbl) {
        static const HleSlot s[] = {
            { 0, hp_addref, "AddRef" }, { 1, hp_release, "Release" }, { 2, hp_malloc, "Malloc" },
            { 3, hp_free, "Free" }, { 4, hp_realloc, "Realloc" }, { 6, hp_checkavail, "CheckAvail" },
            { 7, hp_getmemstats, "GetMemStats" }, { 0, NULL, NULL }
        };
        g_heap_vtbl = hle_vtbl("IHeap", s, 16);
    }
    return G(bobj_new(g_heap_vtbl, 16, 0x01001002));
}
