/*
 * IDisplay / IBitmap / IDIB.
 * The game renders in software into the device bitmap (an IDIB with direct
 * pixel access) and calls IDISPLAY_Update to show it.
 */
#include "brew.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define AEECLSID_DIB      0x01001045u
#define AEEIID_DIB_OLD    0x01001029u   /* asked for by the release builds (e.g. 800x480 VX11000) */

/* IDIB layout (AEEBitmap.h) */
typedef struct {
    uint32_t pvt;
    uint32_t pPaletteMap;
    uint32_t pBmp;
    uint32_t pRGB;
    uint32_t ncTransparent;
    uint16_t cx, cy;
    int16_t  nPitch;
    uint16_t cntRGB;
    uint8_t  nDepth;
    uint8_t  nColorScheme;
    uint8_t  reserved[6];
    /* private */
    uint32_t refs;
    uint32_t owned;
} DIB;

int brew_screen_w = 320, brew_screen_h = 240;
void brew_set_screen(int w, int h) { if (w > 0 && h > 0) { brew_screen_w = w; brew_screen_h = h; } }

static uint32_t g_bmp_vtbl;
static uint32_t g_disp_vtbl;
static DIB *g_devbmp;
static uint32_t g_display;

static DIB *dib_new(int w, int h)
{
    DIB *d = (DIB *)gmalloc(sizeof(DIB));
    d->pvt = g_bmp_vtbl;
    d->cx = (uint16_t)w;
    d->cy = (uint16_t)h;
    d->nPitch = (int16_t)(w * 2);
    d->nDepth = 16;
    d->nColorScheme = 16; /* IDIB_COLORSCHEME_565 */
    d->pBmp = G(gmalloc(w * h * 2 + 4));
    d->refs = 1;
    d->owned = 1;
    d->ncTransparent = 0xF81F; /* magenta */
    return d;
}

static inline uint16_t rgb_to_565(uint32_t rgb)
{
    /* RGBVAL = 0xBBGGRR00 */
    uint32_t r = (rgb >> 8) & 0xff, g = (rgb >> 16) & 0xff, b = (rgb >> 24) & 0xff;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}
static inline uint32_t n565_to_rgb(uint32_t c)
{
    uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    r = (r << 3) | (r >> 2); g = (g << 2) | (g >> 4); b = (b << 3) | (b >> 2);
    return (b << 24) | (g << 16) | (r << 8);
}

/* ---------------- IBitmap ---------------- */
static uint64_t bm_addref(uint32_t *a) { DIB *d = (DIB *)H(a[0]); return RET(++d->refs); }
static uint64_t bm_release(uint32_t *a)
{
    DIB *d = (DIB *)H(a[0]);
    if (d->refs == 0) return 0;
    d->refs--;
    if (d->refs == 0 && d != g_devbmp) {
        if (d->owned) gfree(H(d->pBmp));
        d->pBmp = 0; d->cx = d->cy = 0;
        return 0;
    }
    return RET(d->refs);
}
static uint64_t bm_qi(uint32_t *a)
{
    DIB *d = (DIB *)H(a[0]);
    uint32_t cls = a[1], pp = a[2];
    if (cls == AEECLSID_DIB || cls == AEEIID_DIB_OLD) {
        d->refs++;
        if (pp) wr32(pp, a[0]);
        return RET(SUCCESS);
    }
    LOG("IBitmap_QueryInterface(%08x) unsupported", cls);
    if (pp) wr32(pp, 0);
    return RET(ECLASSNOTSUPPORT);
}
static uint64_t bm_rgb2native(uint32_t *a) { return RET(rgb_to_565(a[1])); }
static uint64_t bm_native2rgb(uint32_t *a) { return RET(n565_to_rgb(a[1])); }

static inline void put(DIB *d, int x, int y, uint16_t c)
{
    if ((unsigned)x < d->cx && (unsigned)y < d->cy)
        *(uint16_t *)H(d->pBmp + y * d->nPitch + x * 2) = c;
}
static uint64_t bm_drawpixel(uint32_t *a)
{
    put((DIB *)H(a[0]), (int)a[1], (int)a[2], (uint16_t)a[3]);
    return 0;
}
static uint64_t bm_getpixel(uint32_t *a)
{
    DIB *d = (DIB *)H(a[0]);
    int x = (int)a[1], y = (int)a[2];
    if ((unsigned)x >= d->cx || (unsigned)y >= d->cy) return RET(EBADPARM);
    if (a[3]) wr32(a[3], *(uint16_t *)H(d->pBmp + y * d->nPitch + x * 2));
    return RET(SUCCESS);
}
static uint64_t bm_hscan(uint32_t *a)
{
    DIB *d = (DIB *)H(a[0]);
    int y = (int)a[1], x0 = (int)a[2], x1 = (int)a[3];
    uint16_t c = (uint16_t)a[4];
    for (int x = x0; x <= x1; x++) put(d, x, y, c);
    return 0;
}
static void fill_rect(DIB *d, int x, int y, int w, int h, uint16_t c)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) put(d, i, j, c);
}
static uint64_t bm_fillrect(uint32_t *a)
{
    DIB *d = (DIB *)H(a[0]);
    int16_t rc[4];
    memcpy(rc, H(a[1]), 8);
    fill_rect(d, rc[0], rc[1], rc[2], rc[3], (uint16_t)a[2]);
    return 0;
}
static void blit(DIB *dst, int xd, int yd, int w, int h, DIB *src, int xs, int ys, uint32_t rop)
{
    for (int j = 0; j < h; j++) {
        int sy = ys + j, dy = yd + j;
        if ((unsigned)sy >= src->cy || (unsigned)dy >= dst->cy) continue;
        for (int i = 0; i < w; i++) {
            int sx = xs + i, dx = xd + i;
            if ((unsigned)sx >= src->cx || (unsigned)dx >= dst->cx) continue;
            uint16_t c = *(uint16_t *)H(src->pBmp + sy * src->nPitch + sx * 2);
            if (rop == 1 /* AEE_RO_TRANSPARENT */ && c == (uint16_t)src->ncTransparent) continue;
            *(uint16_t *)H(dst->pBmp + dy * dst->nPitch + dx * 2) = c;
        }
    }
}
static uint64_t bm_bltin(uint32_t *a)
{
    blit((DIB *)H(a[0]), (int)a[1], (int)a[2], (int)a[3], (int)a[4], (DIB *)H(a[5]), (int)a[6], (int)a[7], a[8]);
    return RET(SUCCESS);
}
static uint64_t bm_bltout(uint32_t *a)
{
    blit((DIB *)H(a[5]), (int)a[1], (int)a[2], (int)a[3], (int)a[4], (DIB *)H(a[0]), (int)a[6], (int)a[7], a[8]);
    return RET(SUCCESS);
}
static uint64_t bm_getinfo(uint32_t *a)
{
    DIB *d = (DIB *)H(a[0]);
    uint32_t info[3] = { d->cx, d->cy, d->nDepth };
    uint32_t n = a[2] < 12 ? a[2] : 12;
    if (a[1]) memcpy(H(a[1]), info, n);
    return RET(SUCCESS);
}
static uint64_t bm_createcompat(uint32_t *a)
{
    DIB *d = dib_new((int)(a[2] & 0xffff), (int)(a[3] & 0xffff));
    if (a[1]) wr32(a[1], G(d));
    return RET(SUCCESS);
}
static uint64_t bm_settransp(uint32_t *a) { ((DIB *)H(a[0]))->ncTransparent = a[1]; return RET(SUCCESS); }
static uint64_t bm_gettransp(uint32_t *a) { if (a[1]) wr32(a[1], ((DIB *)H(a[0]))->ncTransparent); return RET(SUCCESS); }

/* ---------------- IDisplay ---------------- */
static uint64_t d_addref(uint32_t *a) { (void)a; return RET(1); }
static uint64_t d_release(uint32_t *a) { (void)a; return RET(0); }
static uint64_t d_getfontmetrics(uint32_t *a)
{
    if (a[2]) wr32(a[2], 12);
    if (a[3]) wr32(a[3], 3);
    return RET(15);
}
uint32_t brew_stat_frames;
static uint32_t g_destbm;
static uint64_t d_update(uint32_t *a) { (void)a; brew_stat_frames++; brew_present(); return 0; }
static uint64_t d_backlight(uint32_t *a) { (void)a; return 0; }
/* drawing destination (SetDestination/GetDestination); 0 = device bitmap (g_destbm above) */
static int16_t g_clip[4];
static uint64_t d_setdestination(uint32_t *a)
{
    uint32_t bm = a[1];
    if (bm == G(g_devbmp)) bm = 0;
    if (bm) ((DIB *)H(bm))->refs++;
    if (g_destbm) { DIB *o = (DIB *)H(g_destbm); if (o->refs) o->refs--; }
    g_destbm = bm;
    return RET(SUCCESS);
}
static uint64_t d_getdestination(uint32_t *a)
{
    (void)a;
    DIB *d = g_destbm ? (DIB *)H(g_destbm) : g_devbmp;
    d->refs++;
    return RET(G(d));
}
static uint64_t d_setcliprect(uint32_t *a)
{
    if (a[1]) memcpy(g_clip, H(a[1]), 8);
    else memset(g_clip, 0, sizeof g_clip);
    return 0;
}
static uint64_t d_getdevicebitmap(uint32_t *a)
{
    g_devbmp->refs++;
    if (a[1]) wr32(a[1], G(g_devbmp));
    return RET(SUCCESS);
}
static uint64_t d_drawrect(uint32_t *a)
{
    /* DrawRect(po, const AEERect*, RGBVAL clrFrame, RGBVAL clrFill, uint32 dwFlags) */
    int16_t rc[4];
    memcpy(rc, H(a[1]), 8);
    uint32_t fl = a[4];
    if (fl & 2) fill_rect(g_devbmp, rc[0], rc[1], rc[2], rc[3], rgb_to_565(a[3]));
    if (fl & 1) {
        uint16_t c = rgb_to_565(a[2]);
        fill_rect(g_devbmp, rc[0], rc[1], rc[2], 1, c);
        fill_rect(g_devbmp, rc[0], rc[1] + rc[3] - 1, rc[2], 1, c);
        fill_rect(g_devbmp, rc[0], rc[1], 1, rc[3], c);
        fill_rect(g_devbmp, rc[0] + rc[2] - 1, rc[1], 1, rc[3], c);
    }
    return 0;
}

void brew_display_init(void)
{
    static const HleSlot bslots[] = {
        { 0, bm_addref, "AddRef" }, { 1, bm_release, "Release" }, { 2, bm_qi, "QueryInterface" },
        { 3, bm_rgb2native, "RGBToNative" }, { 4, bm_native2rgb, "NativeToRGB" },
        { 5, bm_drawpixel, "DrawPixel" }, { 6, bm_getpixel, "GetPixel" },
        { 8, bm_hscan, "DrawHScanline" }, { 9, bm_fillrect, "FillRect" },
        { 10, bm_bltin, "BltIn" }, { 11, bm_bltout, "BltOut" }, { 12, bm_getinfo, "GetInfo" },
        { 13, bm_createcompat, "CreateCompatibleBitmap" },
        { 14, bm_settransp, "SetTransparencyColor" }, { 15, bm_gettransp, "GetTransparencyColor" },
        { 0, NULL, NULL }
    };
    g_bmp_vtbl = hle_vtbl("IBitmap", bslots, 32);
    static const HleSlot dslots[] = {
        { 0, d_addref, "AddRef" }, { 1, d_release, "Release" },
        { 0, NULL, NULL }
    };
    (void)d_getfontmetrics; (void)d_update; (void)d_backlight; (void)d_drawrect;
    static HleSlot dyn[12];
    int k = 0;
    dyn[k++] = (HleSlot){ 0, d_addref, "AddRef" };
    dyn[k++] = (HleSlot){ 1, d_release, "Release" };
    dyn[k++] = (HleSlot){ 7, d_update, "Update" };
    dyn[k++] = (HleSlot){ 9, d_backlight, "Backlight" };
    dyn[k++] = (HleSlot){ 14, d_setdestination, "SetDestination" };
    dyn[k++] = (HleSlot){ 15, d_getdestination, "GetDestination" };
    dyn[k++] = (HleSlot){ 16, d_getdevicebitmap, "GetDeviceBitmap" };
    dyn[k++] = (HleSlot){ 18, d_setcliprect, "SetClipRect" };
    dyn[k] = (HleSlot){ 0, NULL, NULL };
    (void)dslots;
    g_disp_vtbl = hle_vtbl("IDisplay", dyn, 48);
    g_devbmp = dib_new(SCREEN_W, SCREEN_H);
    g_display = G(bobj_new(g_disp_vtbl, 32, 0x01001001));
}

uint32_t brew_new_display(void) { return g_display; }
/* current drawing destination for IImage_Draw & co: set by IDISPLAY_SetDestination, else the device */
uint32_t brew_display_dest(void) { return g_destbm ? g_destbm : G(g_devbmp); }

/* The game skips the 3D drawing for a frame or two when it switches into a cutscene, which shows
 * up as a short black flash; subtitles and their box may already be drawn into it. Only the scene
 * area (between the HUD at the top and the subtitle box at the bottom) is checked: if it is almost
 * completely black and the previous picture was not dark, the frame is held back and the previous
 * picture stays on screen. "Black" means visibly black: pixels up to 2/31 brightness count as black,
 * so the first frames of a fade-in from black are treated like black as well. Fades to black are not
 * affected (the frames before are already dark); the loading picture stays up to BLACK_HOLD_MS until
 * the next scene becomes visible, after that the black is shown. */
#define BLACK_HOLD_MS    4000
#define FADE_MS          300   /* cross-fade from a held picture into the next scene */
#define BLACK_MAX_PCT    3     /* at most this share of non-black pixels in the scene area */
#define BRIGHT_MIN_LUM   3     /* average of r5+g6/2+b5 (0..93) in the scene area: "not dark" */
/* Translucent red glow from the screen edge the hit came from (replaces the game's red bars).
 * The centre of a radial falloff sits on the screen border in the attack direction, which gives
 * an arc-shaped glow; it fades out with the game's hit timer (10 -> 0, about half a second). */
extern volatile int brew_dmg_timer, brew_dmg_angle;
#define DMG_TIMER_MAX 10
#define DMG_ALPHA_MAX 150      /* of 256: strongest tint right at the edge */
static const uint16_t *damage_overlay(const uint8_t *base, int w, int h, int pitch)
{
    static uint16_t *buf;
    static int bufsz;
    int timer = brew_dmg_timer;
    if (timer <= 0) return NULL;
    if (timer > DMG_TIMER_MAX) timer = DMG_TIMER_MAX;
    if (bufsz < w * h) { free(buf); buf = (uint16_t *)malloc((size_t)w * h * 2); bufsz = buf ? w * h : 0; }
    if (!buf) return NULL;
    for (int y = 0; y < h; y++) memcpy(buf + y * w, base + y * pitch, (size_t)w * 2);

    /* border point in the attack direction: 0 = front (top edge), +90 = left, -90 = right, 180 = back */
    float ang = (float)brew_dmg_angle * 3.14159265f / 180.0f;
    float dx = -sinf(ang), dy = -cosf(ang);
    float sx = fabsf(dx) > 1e-4f ? (w * 0.5f) / fabsf(dx) : 1e9f;
    float sy = fabsf(dy) > 1e-4f ? (h * 0.5f) / fabsf(dy) : 1e9f;
    float sc = sx < sy ? sx : sy;
    int px = (int)(w * 0.5f + dx * sc), py = (int)(h * 0.5f + dy * sc);
    int r = h * 2 / 3;                           /* glow radius: 160 px at 320x240 */
    long r2 = (long)r * r;
    /* quick fade-in (first two frames of the timer), then fade out */
    int fade = timer >= DMG_TIMER_MAX - 1 ? 256 * (DMG_TIMER_MAX + 1 - timer) / 3 + 85 : 256 * timer / (DMG_TIMER_MAX - 2);
    if (fade > 256) fade = 256;
    int amax = DMG_ALPHA_MAX * fade / 256;
    int x0 = px - r < 0 ? 0 : px - r, x1 = px + r > w ? w : px + r;
    int y0 = py - r < 0 ? 0 : py - r, y1 = py + r > h ? h : py + r;
    for (int y = y0; y < y1; y++) {
        uint16_t *row = buf + y * w;
        long ddy = (long)(y - py) * (y - py);
        for (int x = x0; x < x1; x++) {
            long d2 = ddy + (long)(x - px) * (x - px);
            if (d2 >= r2) continue;
            int f = 256 - (int)(d2 * 256 / r2);  /* 256 at the edge point .. 0 at the radius */
            f = f * f >> 8;                      /* soft falloff */
            int a = f * amax >> 8;
            uint16_t c = row[x];
            int cr = c >> 11, cg = (c >> 5) & 63, cb = c & 31;
            cr += (31 - cr) * a >> 8;
            cg -= cg * a >> 8;
            cb -= cb * a >> 8;
            row[x] = (uint16_t)((cr << 11) | (cg << 5) | cb);
        }
    }
    return buf;
}

void brew_present(void)
{
    const uint8_t *base = (const uint8_t *)H(g_devbmp->pBmp);
    int w = g_devbmp->cx, h = g_devbmp->cy, pitch = g_devbmp->nPitch;
    static int s_prev_bright;
    static uint32_t s_hold_since;
    int y0 = h / 6, y1 = h * 3 / 4;          /* 320x240: rows 40..179 */
    int samples = 0, nonzero = 0;
    long lum = 0;
    for (int y = y0; y < y1; y += 2) {
        const uint16_t *row = (const uint16_t *)(base + y * pitch);
        for (int x = 0; x < w; x += 2) {
            uint16_t c = row[x];
            samples++;
            if (c) {
                int r = c >> 11, g = (c >> 6) & 31, b = c & 31;
                lum += r + g + b;
                if (r >= 3 || g >= 3 || b >= 3) nonzero++;   /* visibly lit; darker counts as black */
            }
        }
    }
    int black = samples && nonzero * 100 <= samples * BLACK_MAX_PCT;
    int bright = samples && lum / samples >= BRIGHT_MIN_LUM;
    static int s_stat = -1;
    if (s_stat < 0) s_stat = getenv("PSTAT") != NULL;
    if (s_stat) LOG("PSTAT t=%u nonblack=%d%% lum=%ld black=%d prevbright=%d", plat_time_ms(),
                    samples ? nonzero * 100 / samples : 0, samples ? lum / samples : 0, black, s_prev_bright);
    uint32_t now = plat_time_ms();
    if (black && s_prev_bright) {
        if (!s_hold_since) s_hold_since = now ? now : 1;
        if ((int32_t)(now - s_hold_since) < BLACK_HOLD_MS) return;
    }
    int was_holding = s_hold_since != 0;
    s_hold_since = 0;
    s_prev_bright = bright;

    const uint16_t *out = (const uint16_t *)base;
    int outpitch = pitch;
    const uint16_t *dmg = damage_overlay(base, w, h, pitch);
    if (dmg) { out = dmg; outpitch = w * 2; }

    /* Soft transition: after a held picture (see above) the held picture is cross-faded into the
     * new scene over FADE_MS instead of switching hard (also into black once the hold expires). */
    static uint16_t *s_last, *s_fade;
    static int s_lastw, s_lasth, s_have_last;
    static uint32_t s_fade_start;
    if (s_lastw != w || s_lasth != h) {
        free(s_last); free(s_fade);
        s_last = (uint16_t *)malloc((size_t)w * h * 2);
        s_fade = (uint16_t *)malloc((size_t)w * h * 2);
        s_lastw = (s_last && s_fade) ? w : 0; s_lasth = (s_last && s_fade) ? h : 0;
        s_have_last = 0; s_fade_start = 0;
    }
    if (was_holding && s_have_last && s_lastw) s_fade_start = now ? now : 1;
    if (s_fade_start) {
        uint32_t el = now - s_fade_start;
        if (el >= FADE_MS) {
            s_fade_start = 0;
        } else {
            int a = (int)(el * 256 / FADE_MS);            /* 0 = held picture .. 256 = new picture */
            for (int y = 0; y < h; y++) {
                const uint16_t *o = s_last + y * w;
                const uint16_t *n = (const uint16_t *)((const uint8_t *)out + y * outpitch);
                uint16_t *d = s_fade + y * w;
                for (int x = 0; x < w; x++) {
                    uint16_t c0 = o[x], c1 = n[x];
                    int r = ((c0 >> 11) * (256 - a) + (c1 >> 11) * a) >> 8;
                    int g = (((c0 >> 5) & 63) * (256 - a) + ((c1 >> 5) & 63) * a) >> 8;
                    int b = ((c0 & 31) * (256 - a) + (c1 & 31) * a) >> 8;
                    d[x] = (uint16_t)((r << 11) | (g << 5) | b);
                }
            }
            plat_present(s_fade, w, h, w * 2);
            return;                                        /* the held picture stays the fade source */
        }
    }
    plat_present(out, w, h, outpitch);
    if (s_lastw) {                                         /* remember the shown picture */
        for (int y = 0; y < h; y++)
            memcpy(s_last + y * w, (const uint8_t *)out + y * outpitch, (size_t)w * 2);
        s_have_last = 1;
    }
}
