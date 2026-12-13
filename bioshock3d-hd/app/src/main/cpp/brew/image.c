/*
 * IImage (PNG/BMP viewer, class 0x01004004) and IMemAStream (class 0x0100100c).
 * Vtable order verified from the game's call sites:
 *   IImage: 2 Draw, 3 DrawFrame, 4 GetInfo, 5 SetParm, 6 Start, 7 Stop, 8 SetStream, 9 HandleEvent, 10 Notify
 */
#include "brew.h"
#include "png.h"
#include <stdio.h>
#include <stdlib.h>

/* ---------------- IMemAStream ---------------- */
typedef struct { BObj base; uint32_t buf, size, pos, pfnfree, freedata; } MemStream;
static uint32_t g_ms_vtbl;

static uint64_t ms_addref(uint32_t *a) { BObj *o = (BObj *)H(a[0]); return RET(++o->refs); }
static uint64_t ms_release(uint32_t *a)
{
    MemStream *m = (MemStream *)H(a[0]);
    if (m->base.refs == 0) return 0;
    if (--m->base.refs == 0) {
        if (m->pfnfree) guest_call(m->pfnfree, 1, m->freedata);
        m->pfnfree = 0;
        return 0;
    }
    return RET(m->base.refs);
}
static uint64_t ms_readable(uint32_t *a) { if (a[1]) brew_defer(a[1], a[2]); return 0; }
static uint64_t ms_read(uint32_t *a)
{
    MemStream *m = (MemStream *)H(a[0]);
    uint32_t n = a[2];
    if (m->pos >= m->size) return 0;
    if (n > m->size - m->pos) n = m->size - m->pos;
    memcpy(H(a[1]), H(m->buf + m->pos), n);
    m->pos += n;
    return RET(n);
}
static uint64_t ms_cancel(uint32_t *a) { (void)a; return 0; }
static uint64_t ms_set(uint32_t *a)
{
    MemStream *m = (MemStream *)H(a[0]);
    m->buf = a[1]; m->size = a[2]; m->pos = a[3]; m->pfnfree = 0;
    return 0;
}
static uint64_t ms_setex(uint32_t *a)
{
    MemStream *m = (MemStream *)H(a[0]);
    m->buf = a[1]; m->size = a[2]; m->pos = a[3]; m->pfnfree = a[4]; m->freedata = a[5];
    return 0;
}
uint32_t brew_new_memstream(void)
{
    if (!g_ms_vtbl) {
        static const HleSlot s[] = {
            { 0, ms_addref, "AddRef" }, { 1, ms_release, "Release" }, { 2, ms_readable, "Readable" },
            { 3, ms_read, "Read" }, { 4, ms_cancel, "Cancel" }, { 5, ms_set, "Set" }, { 6, ms_setex, "SetEx" },
            { 0, NULL, NULL }
        };
        g_ms_vtbl = hle_vtbl("IMemAStream", s, 16);
    }
    return G(bobj_new(g_ms_vtbl, sizeof(MemStream), 0x0100100c));
}

/* ---------------- IImage ---------------- */
typedef struct {
    BObj base;
    int w, h;
    uint16_t *pix;
    uint8_t *alpha;
    int ox, oy, cx, cy;    /* IPARM_OFFSET / IPARM_SIZE */
    int cxframe, nframes, rop;
    uint32_t notify, notify_user;
} Image;
static uint32_t g_img_vtbl;

static void img_decode(Image *im, const uint8_t *data, uint32_t len)
{
    free(im->pix); free(im->alpha);
    im->pix = NULL; im->alpha = NULL; im->w = im->h = 0;
    if (len >= 8 && data[0] == 0x89 && data[1] == 'P') {
        PngImage p;
        if (png_decode(data, len, &p) == 0) {
            im->w = p.w; im->h = p.h;
            im->pix = (uint16_t *)malloc((size_t)p.w * p.h * 2);
            im->alpha = (uint8_t *)malloc((size_t)p.w * p.h);
            for (int i = 0; i < p.w * p.h; i++) {
                const uint8_t *c = p.rgba + i * 4;
                im->pix[i] = (uint16_t)(((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3));
                im->alpha[i] = c[3];
            }
            png_free(&p);
        }
    } else if (len >= 54 && data[0] == 'B' && data[1] == 'M') {
        uint32_t off, hs; int32_t w, h; uint16_t bpp; uint32_t comp, ncol;
        memcpy(&off, data + 10, 4); memcpy(&hs, data + 14, 4);
        memcpy(&w, data + 18, 4); memcpy(&h, data + 22, 4); memcpy(&bpp, data + 28, 2);
        memcpy(&comp, data + 30, 4); memcpy(&ncol, data + 46, 4);
        int flip = h > 0; if (h < 0) h = -h;
        if (w > 0 && h > 0 && w < 4096 && h < 4096 && comp == 0) {
            const uint8_t *pal = data + 14 + hs;
            if (!ncol && bpp <= 8) ncol = 1u << bpp;
            int stride = ((w * bpp + 31) / 32) * 4;
            im->w = w; im->h = h;
            im->pix = (uint16_t *)malloc((size_t)w * h * 2);
            im->alpha = (uint8_t *)malloc((size_t)w * h);
            for (int y = 0; y < h; y++) {
                const uint8_t *row = data + off + (size_t)(flip ? h - 1 - y : y) * stride;
                if (row + stride > data + len) break;
                for (int x = 0; x < w; x++) {
                    uint8_t r = 0, g = 0, b = 0;
                    if (bpp <= 8) {
                        int idx = (row[(x * bpp) >> 3] >> (8 - bpp - ((x * bpp) & 7))) & ((1 << bpp) - 1);
                        b = pal[idx * 4]; g = pal[idx * 4 + 1]; r = pal[idx * 4 + 2];
                    } else if (bpp == 24) { b = row[x * 3]; g = row[x * 3 + 1]; r = row[x * 3 + 2]; }
                    else if (bpp == 32) { b = row[x * 4]; g = row[x * 4 + 1]; r = row[x * 4 + 2]; }
                    else if (bpp == 16) { uint16_t v = (uint16_t)(row[x * 2] | (row[x * 2 + 1] << 8));
                        r = (uint8_t)(((v >> 10) & 31) << 3); g = (uint8_t)(((v >> 5) & 31) << 3); b = (uint8_t)((v & 31) << 3); }
                    uint16_t c = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
                    im->pix[y * w + x] = c;
                    im->alpha[y * w + x] = (c == 0xF81F) ? 0 : 255; /* magenta = transparent */
                }
            }
        }
    } else {
        LOG("IImage: unknown image format (%u bytes)", len);
    }
    im->cx = im->w; im->cy = im->h; im->ox = im->oy = 0;
    im->cxframe = im->w; im->nframes = 1;
}

static void img_blit(Image *im, int sx, int sy, int w, int h, int dx, int dy)
{
    uint32_t dst = brew_display_dest();
    if (!dst || !im->pix) return;
    uint32_t pBmp = rd32(dst + 8);
    int cxd = rd16(dst + 20), cyd = rd16(dst + 22), pitch = (int16_t)rd16(dst + 24);
    for (int j = 0; j < h; j++) {
        int iy = sy + j, oy = dy + j;
        if (iy < 0 || iy >= im->h || oy < 0 || oy >= cyd) continue;
        uint16_t *drow = (uint16_t *)H(pBmp + oy * pitch);
        for (int i = 0; i < w; i++) {
            int ix = sx + i, ox = dx + i;
            if (ix < 0 || ix >= im->w || ox < 0 || ox >= cxd) continue;
            int k = iy * im->w + ix;
            uint8_t a = im->alpha[k];
            if (a < 128) continue;
            drow[ox] = im->pix[k];
        }
    }
}

static uint64_t im_addref(uint32_t *a) { BObj *o = (BObj *)H(a[0]); return RET(++o->refs); }
static uint64_t im_release(uint32_t *a)
{
    Image *im = (Image *)H(a[0]);
    if (im->base.refs == 0) return 0;
    if (--im->base.refs == 0) {
        free(im->pix); free(im->alpha);
        im->pix = NULL; im->alpha = NULL;
        return 0;
    }
    return RET(im->base.refs);
}
static uint64_t im_draw(uint32_t *a)
{
    Image *im = (Image *)H(a[0]);
    img_blit(im, im->ox, im->oy, im->cx, im->cy, (int)a[1], (int)a[2]);
    return 0;
}
static uint64_t im_drawframe(uint32_t *a)
{
    Image *im = (Image *)H(a[0]);
    int f = (int)a[1];
    if (f < 0) f = 0;
    int cxf = im->cxframe > 0 ? im->cxframe : im->w;
    img_blit(im, f * cxf, 0, cxf, im->h, (int)a[2], (int)a[3]);
    return 0;
}
static uint64_t im_getinfo(uint32_t *a)
{
    Image *im = (Image *)H(a[0]);
    uint32_t p = a[1];
    if (!p) return 0;
    wr16(p, (uint16_t)im->w);
    wr16(p + 2, (uint16_t)im->h);
    wr16(p + 4, 65535);
    U8(p + 6) = im->nframes > 1;
    U8(p + 7) = 0;
    wr16(p + 8, (uint16_t)(im->cxframe > 0 ? im->cxframe : im->w));
    return 0;
}
static uint64_t im_setparm(uint32_t *a)
{
    Image *im = (Image *)H(a[0]);
    int p1 = (int)a[2], p2 = (int)a[3];
    switch (a[1]) {
    case 0: im->cx = p1; im->cy = p2; break;          /* IPARM_SIZE */
    case 1: im->ox = p1; im->oy = p2; break;          /* IPARM_OFFSET */
    case 2: if (p1 > 0) { im->cxframe = p1; im->nframes = im->w / p1; } break; /* IPARM_CXFRAME */
    case 3: if (p1 > 0) { im->nframes = p1; im->cxframe = im->w / p1; } break; /* IPARM_NFRAMES */
    default: im->rop = p1; break;
    }
    return 0;
}
static uint64_t im_start(uint32_t *a) { return im_draw(a); }
static uint64_t im_stop(uint32_t *a) { (void)a; return 0; }
static uint64_t im_setstream(uint32_t *a)
{
    Image *im = (Image *)H(a[0]);
    uint32_t s = a[1];
    if (!s) return 0;
    if (rd32(s) == g_ms_vtbl) {
        MemStream *m = (MemStream *)H(s);
        img_decode(im, (const uint8_t *)H(m->buf + m->pos), m->size - m->pos);
    } else {
        /* generic IAStream: read everything through its Read method */
        uint32_t cap = 65536, n = 0;
        uint8_t *buf = (uint8_t *)gmalloc(cap);
        for (;;) {
            if (n == cap) { buf = (uint8_t *)grealloc(buf, cap * 2); cap *= 2; }
            int32_t r = (int32_t)guest_call(rd32(rd32(s) + 12), 3, s, G(buf + n), cap - n);
            if (r <= 0) break;
            n += (uint32_t)r;
        }
        img_decode(im, buf, n);
        gfree(buf);
    }
    if (rt_verbose) LOG("IImage_SetStream: %dx%d", im->w, im->h);
    if (im->notify) {
        uint32_t info = G(gmalloc(12));
        uint32_t ia[2] = { a[0], info };
        im_getinfo(ia);
        guest_call(im->notify, 4, im->notify_user, a[0], info, im->pix ? 0 : EFAILED);
        gfree(H(info));
    }
    return 0;
}
static uint64_t im_handleevent(uint32_t *a) { (void)a; return 0; }
static uint64_t im_notify(uint32_t *a)
{
    Image *im = (Image *)H(a[0]);
    im->notify = a[1];
    im->notify_user = a[2];
    if (im->pix && im->notify) {
        uint32_t info = G(gmalloc(12));
        uint32_t ia[2] = { a[0], info };
        im_getinfo(ia);
        guest_call(im->notify, 4, im->notify_user, a[0], info, 0);
        gfree(H(info));
    }
    return 0;
}

uint32_t brew_new_image(uint32_t clsid)
{
    if (!g_img_vtbl) {
        static const HleSlot s[] = {
            { 0, im_addref, "AddRef" }, { 1, im_release, "Release" }, { 2, im_draw, "Draw" },
            { 3, im_drawframe, "DrawFrame" }, { 4, im_getinfo, "GetInfo" }, { 5, im_setparm, "SetParm" },
            { 6, im_start, "Start" }, { 7, im_stop, "Stop" }, { 8, im_setstream, "SetStream" },
            { 9, im_handleevent, "HandleEvent" }, { 10, im_notify, "Notify" },
            { 0, NULL, NULL }
        };
        g_img_vtbl = hle_vtbl("IImage", s, 16);
    }
    return G(bobj_new(g_img_vtbl, sizeof(Image), clsid));
}
