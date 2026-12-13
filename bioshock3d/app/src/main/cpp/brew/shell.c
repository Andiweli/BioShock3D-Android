#define _GNU_SOURCE
/*
 * IShell, timers, callbacks and the application event loop.
 */
#include "brew.h"
#include <stdio.h>
#include <stdlib.h>

static uint32_t g_shell;      /* IShell object */
static uint32_t g_module;     /* IModule returned by AEEMod_Load */
static uint32_t g_applet;     /* IApplet */
static uint32_t g_helpers;
static uint8_t *g_modmem;
static uint32_t g_modbase;
static char g_moddir[512];
static uint32_t g_modsize;
int brew_exit_requested = 0;

#define APP_CLSID 0x0102d575u

uint32_t brew_shell(void) { return g_shell; }
uint32_t brew_app_instance(void) { return g_applet; }

/* ---------------- timers ---------------- */
#define MAX_TIMERS 64
typedef struct { int used; uint32_t expire, pfn, user; uint32_t seq; int fast; } Timer;

/* Frame limiter: the game asks for 2 ms between frames ("as fast as possible") and moves
 * the player by a fixed step per frame. On a fast CPU this would run far too fast, so short
 * timers of the same callback fire at most every g_min_period ms. */
static uint32_t g_min_period = 50;
#define MAXPACE 16
static struct { uint32_t pfn, last; } g_pace[MAXPACE];
void brew_set_frame_limit(int fps) { g_min_period = fps > 0 ? (uint32_t)(1000 / fps) : 0; }
static uint32_t *pace_slot(uint32_t pfn)
{
    for (int i = 0; i < MAXPACE; i++) if (g_pace[i].pfn == pfn) return &g_pace[i].last;
    for (int i = 0; i < MAXPACE; i++) if (!g_pace[i].pfn) { g_pace[i].pfn = pfn; g_pace[i].last = 0; return &g_pace[i].last; }
    return NULL;
}
static Timer g_timers[MAX_TIMERS];
static uint32_t g_timer_seq;

void brew_set_timer(uint32_t ms, uint32_t pfn, uint32_t user)
{
    int slot = -1;
    for (int i = 0; i < MAX_TIMERS; i++)
        if (g_timers[i].used && g_timers[i].pfn == pfn && g_timers[i].user == user) { slot = i; break; }
    if (slot < 0)
        for (int i = 0; i < MAX_TIMERS; i++) if (!g_timers[i].used) { slot = i; break; }
    if (slot < 0) { LOG("timer table full"); return; }
    g_timers[slot].used = 1;
    uint32_t now = plat_time_ms();
    g_timers[slot].expire = now + ms;
    g_timers[slot].fast = ms <= 10;
    if (g_min_period && ms <= 10) {
        uint32_t *last = pace_slot(pfn);
        if (last && *last) {
            uint32_t earliest = *last + g_min_period;
            if ((int32_t)(earliest - g_timers[slot].expire) > 0) g_timers[slot].expire = earliest;
        }
    }
    g_timers[slot].pfn = pfn;
    g_timers[slot].user = user;
    g_timers[slot].seq = ++g_timer_seq;
}

void brew_cancel_timer(uint32_t pfn, uint32_t user)
{
    for (int i = 0; i < MAX_TIMERS; i++)
        if (g_timers[i].used && g_timers[i].user == user && (pfn == 0 || g_timers[i].pfn == pfn))
            g_timers[i].used = 0;
}

int brew_timer_pending(uint32_t pfn, uint32_t user)
{
    for (int i = 0; i < MAX_TIMERS; i++)
        if (g_timers[i].used && g_timers[i].pfn == pfn && g_timers[i].user == user)
            return 1;
    return 0;
}

/* ---------------- callbacks (AEECallback) ---------------- */
#define MAX_CBS 64
static uint32_t g_cbs[MAX_CBS];
static int g_ncbs;
static uint32_t g_cancel_fn;

static uint64_t cb_cancel(uint32_t *a)
{
    uint32_t pcb = a[0];
    for (int i = 0; i < g_ncbs; i++)
        if (g_cbs[i] == pcb) { memmove(&g_cbs[i], &g_cbs[i + 1], (g_ncbs - i - 1) * 4); g_ncbs--; break; }
    wr32(pcb + 8, 0);
    wr32(pcb + 12, 0);
    return 0;
}

void brew_resume_cb(uint32_t pcb)
{
    /* AEECallback: pNext, pmc, pfnCancel, pCancelData, pfnNotify, pNotifyData, pReserved */
    for (int i = 0; i < g_ncbs; i++) if (g_cbs[i] == pcb) return;
    if (g_ncbs >= MAX_CBS) { LOG("callback queue full"); return; }
    g_cbs[g_ncbs++] = pcb;
    wr32(pcb + 8, g_cancel_fn);
    wr32(pcb + 12, pcb);
}

/* ---------------- deferred calls ---------------- */
#define MAX_DEFER 64
static uint32_t g_defer[MAX_DEFER][2];
static int g_ndefer;
void brew_defer(uint32_t pfn, uint32_t user)
{
    if (g_ndefer >= MAX_DEFER) { LOG("defer queue full"); return; }
    g_defer[g_ndefer][0] = pfn; g_defer[g_ndefer][1] = user; g_ndefer++;
}

/* ---------------- events ---------------- */
#define MAX_EVQ 64
typedef struct { uint32_t evt, wp, dw; } Ev;
static Ev g_evq[MAX_EVQ];
static int g_evn;

int brew_diag;              /* log key events and statistics (set by the frontend) */
uint32_t brew_stat_events, brew_stat_timers;

uint32_t brew_send_event(uint32_t evt, uint32_t wp, uint32_t dw)
{
    if (!g_applet) return 0;
    uint32_t vt = rd32(g_applet);
    brew_stat_events++;
    uint32_t r = guest_call(rd32(vt + 8), 4, g_applet, evt & 0xffff, wp & 0xffff, dw) & 0xff;
    if (brew_diag && (evt & 0xffff) >= EVT_KEY && (evt & 0xffff) <= EVT_KEY_RELEASE)
        LOG("event %s key %04x -> game %s", (evt & 0xffff) == EVT_KEY ? "KEY" : (evt & 0xffff) == EVT_KEY_PRESS ? "PRESS" : "RELEASE",
            wp & 0xffff, r ? "accepted" : "ignored");
    return r;
}

void brew_post_event(uint32_t evt, uint32_t wp, uint32_t dw)
{
    if (g_evn >= MAX_EVQ) return;
    g_evq[g_evn].evt = evt; g_evq[g_evn].wp = wp; g_evq[g_evn].dw = dw;
    g_evn++;
}

/* ---------------- IShell ---------------- */

static uint64_t sh_addref(uint32_t *a) { (void)a; return RET(1); }
static uint64_t sh_release(uint32_t *a) { (void)a; return RET(0); }
static uint64_t sh_createinstance(uint32_t *a)
{
    uint32_t clsid = a[1], pp = a[2];
    uint32_t obj = brew_create_instance(clsid);
    { extern uint32_t rt_caller_lr, rt_mod_base; if (rt_verbose) LOG("ISHELL_CreateInstance(%08x) -> %08x  from mod+%06x", clsid, obj, rt_caller_lr - rt_mod_base); }
    if (pp) wr32(pp, obj);
    return RET(obj ? SUCCESS : ECLASSNOTSUPPORT);
}

static uint64_t sh_canceltimer(uint32_t *a)
{
    if (a[1] == 0 && a[2] == 0) {           /* cancel everything (used on exit) */
        for (int i = 0; i < MAX_TIMERS; i++) g_timers[i].used = 0;
        return RET(SUCCESS);
    }
    brew_cancel_timer(a[1], a[2]);
    return RET(SUCCESS);
}
static uint64_t sh_closeapplet(uint32_t *a)
{
    (void)a;
    LOG("ISHELL_CloseApplet -> exit requested");
    brew_exit_requested = 1;
    return RET(SUCCESS);
}
static uint64_t sh_settimer(uint32_t *a)
{
    if (getenv("TLOG")) { extern uint32_t rt_caller_lr, rt_mod_base; LOG("T %u SetTimer(%d ms, pfn=mod+%06x) from mod+%06x", plat_time_ms(), (int)a[1], a[2] - rt_mod_base, rt_caller_lr - rt_mod_base); }
    brew_set_timer(a[1], a[2], a[3]);
    return RET(SUCCESS);
}

static uint64_t sh_getdeviceinfo(uint32_t *a)
{
    uint32_t p = a[1];
    if (!p) return 0;
    uint8_t di[64];
    memset(di, 0, sizeof di);
    uint16_t w = SCREEN_W, h = SCREEN_H, depth = 16, sz = 64;
    memcpy(di + 0, &w, 2);
    memcpy(di + 2, &h, 2);
    memcpy(di + 14, &depth, 2);
    /* the game reads total RAM at offset 24 */
    uint32_t ram = 24u << 20;
    memcpy(di + 20, &ram, 4);
    memcpy(di + 24, &ram, 4);
    uint16_t kclose = AVK_END;
    memcpy(di + 32, &kclose, 2);
    memcpy(di + 40, &sz, 2);
    memcpy(H(p), di, 64);
    return 0;
}
static uint64_t sh_getdeviceinfoex(uint32_t *a)
{
    if (rt_verbose > 1) LOG("GetDeviceInfoEx(item %u) unsupported", a[1]);
    return RET(EUNSUPPORTED);
}

void brew_shell_init(void)
{
    static const HleSlot slots[] = {
        { 0, sh_addref, "AddRef" },
        { 1, sh_release, "Release" },
        { 2, sh_createinstance, "CreateInstance" },
        { 4, sh_getdeviceinfo, "GetDeviceInfo" },
        { 6, sh_closeapplet, "CloseApplet" },
        { 11, sh_settimer, "SetTimer" },
        { 12, sh_canceltimer, "CancelTimer" },
        { 44, sh_getdeviceinfoex, "GetDeviceInfoEx" },
        { 0, NULL, NULL }
    };
    uint32_t vt = hle_vtbl("IShell", slots, 128);
    g_shell = G(bobj_new(vt, 64, 1));
    g_cancel_fn = hle_fn("AEECallback_Cancel", cb_cancel);
}

uint32_t brew_create_instance(uint32_t clsid)
{
    switch (clsid) {
    case 0x01001001: return brew_new_display();
    case 0x01001002: return brew_new_heap();
    case 0x0100100c: return brew_new_memstream();
    case 0x01004004: return brew_new_image(clsid);
    case 0x01002000: return brew_new_soundplayer(clsid);
    case 0x0102d575:                       /* file manager (prototype SDK) */
    case 0x01001003: return brew_new_filemgr();   /* AEECLSID_FILEMGR (retail builds) */
    default:
        return brew_new_generic(clsid);
    }
}

/* ---------------- generic objects for unknown classes ---------------- */
uint32_t brew_new_generic(uint32_t clsid)
{
    char *name = (char *)malloc(32);
    snprintf(name, 32, "CLS_%08x", clsid);
    static const HleSlot slots[] = {
        { 0, sh_addref, "AddRef" },
        { 1, sh_release, "Release" },
        { 0, NULL, NULL }
    };
    uint32_t vt = hle_vtbl(name, slots, 64);
    return G(bobj_new(vt, 256, clsid));
}

/* ---------------- module / applet ---------------- */

/* ---- game patch: no automatic re-centering of the gaze ----
 * In the LG enV prototype (28.08.2009) every movement key (2, S, Left, Right) calls a routine that
 * blends the view back to the horizon, so a lowered or raised gaze is lost as soon as the player
 * turns or walks. That call is removed; the gaze now only changes with Up/Down (right stick).
 * The patch is applied only if the original code matches exactly. */
static void patch_gaze_recenter(void)
{
    const uint32_t off = 0x65004, orig = 0xeb00ff57 /* bl 0xa4d68 */, repl = 0xe1a00000 /* nop */;
    if (g_modsize < off + 4 || rd32(g_modbase + off) != orig) { LOG("gaze patch: other build, skipped"); return; }
    wr32(g_modbase + off, repl);
    LOG("gaze patch applied (view is not re-centered while turning or walking)");
}

/* Turning rotates the camera around its own axis; with a lowered or raised gaze that axis is tilted,
 * so every turn step slowly levels the view. Both turn calls (Left/Right) are routed through
 * turn_keep_pitch(): it levels the camera, turns it, and sets the pitch again, using camera method
 * slot 4 (the one the game uses for Up/Down). That method turns by about half the given angle, so
 * the pitch is set iteratively and checked with the game's own pitch function. */
#define GAME_PITCH_FN 0x2dd60   /* returns the camera pitch (16.16 degrees, + = down) */
static volatile uint8_t g_keydown[0x80];   /* handset keys 0xE000..0xE07F currently held */
static int key_is_down(uint32_t avk) { return avk >= 0xE000 && avk < 0xE080 && g_keydown[avk - 0xE000]; }
#define PLAYER_YAW    0x278     /* player heading (16.16 degrees), used for the walking direction */
/* Turn speed in permille, set by the frontend from the right stick deflection (D-pad: 1000).
 * The game turns a fixed 10 degrees per frame; this scales camera turn and heading together. */
static volatile int g_turn_scale = 1000;
void brew_set_turn_scale(int permille)
{
    if (permille < 50) permille = 50;
    if (permille > 1000) permille = 1000;
    g_turn_scale = permille;
}
static int32_t cam_pitch(uint32_t cam) { return (int32_t)guest_call(g_modbase + GAME_PITCH_FN, 1, cam); }
static void cam_set_pitch(uint32_t cam, uint32_t pitch_fn, int32_t target)
{
    for (int i = 0; i < 4; i++) {
        int32_t d = target - cam_pitch(cam);
        if (d < 0x200 && d > -0x200) break;
        guest_call(pitch_fn, 2, cam, (uint32_t)(2 * d));
    }
}
static uint64_t h_turn_keep_pitch(uint32_t *a)
{
    uint32_t cam = a[0], angle = a[1], player = a[2];
    int scale = g_turn_scale;
    if (scale < 1000 && player) {
        /* the game has already changed the heading by -angle/2 (10 degrees); reduce both */
        int32_t game_dyaw = -(int32_t)angle / 2;
        int32_t want = (int32_t)((int64_t)game_dyaw * scale / 1000);
        wr32(player + PLAYER_YAW, rd32(player + PLAYER_YAW) - (uint32_t)game_dyaw + (uint32_t)want);
        angle = (uint32_t)(int32_t)((int64_t)(int32_t)angle * scale / 1000);
    }
    uint32_t vt = rd32(cam);
    uint32_t turn = vt + rd32(vt + 0xc), pitch_fn = vt + rd32(vt + 0x10);
    int32_t p = cam_pitch(cam);
    int tilted = p > 0x800 || p < -0x800;
    if (tilted) cam_set_pitch(cam, pitch_fn, 0);              /* level the camera */
    uint32_t r = guest_call(turn, 2, cam, angle);            /* turn around the vertical axis */
    if (tilted) cam_set_pitch(cam, pitch_fn, p);              /* lower/raise the gaze again */
    /* The game skips Up/Down in a frame in which it turns; with the analog right stick both are
     * often held together, so look up/down here exactly like the game would (+-6 units, max 25). */
    if (player && rd32(player + 0x3d8) == 0) {
        int up = key_is_down(0xE031), down = key_is_down(0xE032);
        if (up != down) {
            int32_t q = cam_pitch(cam);
            if (up && q > -0x190000) guest_call(pitch_fn, 2, cam, (uint32_t)-0x60000);
            if (down && q < 0x190000) guest_call(pitch_fn, 2, cam, (uint32_t)0x60000);
        }
    }
    int32_t after = cam_pitch(cam);                          /* also refreshes the game's cache */
    static int s_log = -1;
    if (s_log < 0) s_log = getenv("TURNLOG") != NULL;
    if (s_log) LOG("turn angle=%d pitch before=%d after=%d up=%d down=%d f3d8=%u", (int32_t)angle, p, after,
                   key_is_down(0xE031), key_is_down(0xE032), player ? rd32(player + 0x3d8) : 99);
    return RET(r);
}

/* ---- damage indicator ----
 * The game marks the direction of a hit with solid red bars (top/left/right/bottom), drawn by
 * its HUD routine while the hit timer (player + 0x2a6, set to 10 per hit) runs. The bars are
 * skipped; instead timer and attack angle (player + 0x258, degrees: 0 front, + left, - right)
 * are handed to the display, which fades in a translucent red glow from that screen edge. */
volatile int brew_dmg_timer, brew_dmg_angle;
static uint64_t h_damage_hud(uint32_t *a)
{
    uint32_t player = a[0];
    if (!player) return 0;
    {   /* test harness only: DMGTEST="ms:angle,ms:angle" simulates hits */
        static const char *t = (const char *)-1;
        if (t == (const char *)-1) t = getenv("DMGTEST");
        while (t && *t) {
            int when = atoi(t);
            const char *c = strchr(t, ':');
            if (!c || (int)plat_time_ms() < when) break;
            wr16(player + 0x2a6, 10);
            wr32(player + 0x258, (uint32_t)(atoi(c + 1) << 16));
            t = strchr(c, ',');
            if (t) t++;
        }
    }
    brew_dmg_timer = (int16_t)rd16(player + 0x2a6);
    brew_dmg_angle = (int32_t)rd32(player + 0x258) >> 16;
    return 0;
}

static void patch_damage_hud(void)
{
    /* 0x6da00: ldr r0,[r4,#0x2b8]; ldrb r0,[r0,#0x118]; cmp r0,#1; beq draw;
     *          ldrsh r0,[r7,#0xa6]; cmp r0,#0; ble skip
     * new:     mov r0,r4; mov lr,pc; ldr pc,[pc,#4]; b skip(0x6dd84); nop; .word thunk; nop */
    static const uint32_t orig[7] = { 0xe59402b8, 0xe5d00118, 0xe3500001, 0x0a000002, 0xe1d70af6, 0xe3500000, 0xda0000d9 };
    static const uint32_t repl[7] = { 0xe1a00004, 0xe1a0e00f, 0xe59ff004, 0xea0000dc, 0xe1a00000, 0, 0xe1a00000 };
    /* test variant (DMGBARS): call the thunk, then draw the game's own bars as before
     * mov r0,r4; add lr,pc,#4; ldr pc,[pc,#-4]; .word thunk; ldrsh r0,[r7,#0xa6]; cmp r0,#0; ble skip */
    static const uint32_t bars[7] = { 0xe1a00004, 0xe28fe004, 0xe51ff004, 0, 0xe1d70af6, 0xe3500000, 0xda0000d9 };
    const uint32_t off = 0x6da00;
    const uint32_t *use = getenv("DMGBARS") ? bars : repl;
    if (g_modsize < off + 28) return;
    for (int k = 0; k < 7; k++)
        if (rd32(g_modbase + off + 4 * k) != orig[k]) { LOG("damage patch: other build, skipped"); return; }
    uint32_t thunk = hle_fn("damage_hud", h_damage_hud);
    for (int k = 0; k < 7; k++) wr32(g_modbase + off + 4 * k, use[k] ? use[k] : thunk);
    LOG(use == repl ? "damage patch applied (red glow instead of bars)" : "damage patch: test mode, game bars kept");
}

/* ---- main menu fixes ----
 * 1) With a save present the main menu also lists LOAD; in that variant the prototype draws
 *    CONTINUE and NEW GAME with text styles 0/1 (grey / plain font) instead of style 13 (the
 *    menu font used for all other entries and in the variant without LOAD).
 * 2) Centred text (0x5acf8) sums the glyph widths without the last character, so every centred
 *    line sits half a character too far right (e.g. next to the centred menu highlight). */
static void patch_menu(void)
{
    static const struct { uint32_t off, orig, repl; } p[] = {
        { 0x913f0, 0xe0712003, 0xe3a0200d },   /* CONTINUE: rsbs r2,r1,r3   -> mov r2,#13 */
        { 0x913f4, 0x33a02000, 0xe1a00000 },   /*           movcc r2,#0     -> nop        */
        { 0x91468, 0x13a02000, 0xe3a0200d },   /* NEW GAME: movne r2,#0     -> mov r2,#13 */
        { 0x9146c, 0x03a02001, 0xe1a00000 },   /*           moveq r2,#1     -> nop        */
        { 0x5ad54, 0xe24a0001, 0xe1a0000a },   /* centring: sub r0,r10,#1   -> mov r0,r10 */
    };
    int n = (int)(sizeof p / sizeof p[0]);
    if (g_modsize < 0x91470) return;
    for (int k = 0; k < n; k++)
        if (rd32(g_modbase + p[k].off) != p[k].orig) { LOG("menu patch: other build, skipped"); return; }
    for (int k = 0; k < n; k++) wr32(g_modbase + p[k].off, p[k].repl);
    LOG("menu patch applied (menu font, centred text)");
}

/* ---- hacking minigame (pipes) ----
 * The cursor of the hacking minigame moves with LEFT/RIGHT, but up/down only with the number
 * keys 2/8 (LG enV build). The two key constants are used only by this routine (6 places), so
 * they are switched to UP/DOWN: D-pad and right stick now move the cursor in all directions. */
static void patch_minigame_keys(void)
{
    static const struct { uint32_t off, orig, repl; } p[] = {
        { 0xc9794, 0xe029, 0xe032 },           /* '8' -> AVK_DOWN */
        { 0xc9798, 0xe023, 0xe031 },           /* '2' -> AVK_UP   */
    };
    /* Action keys: in the original, W (X button) reveals a hidden tile or swaps the tile under
     * the cursor with the held piece, while OK (A / RT) speeds up the flow - pressing the natural
     * confirm button makes the puzzle faster instead of changing a pipe. The two roles are
     * swapped by redirecting three loads (the OK constant itself is shared with the help pages):
     * 0xc8984/0xc89c0 load OK instead of W, 0xc9070 loads W instead of OK. */
    static const struct { uint32_t off, orig, repl; } q[] = {
        { 0xc8984, 0xe59f1e10, 0xe51f127c },   /* ldr r1,=W  -> ldr r1,=OK (0xc8710) */
        { 0xc89c0, 0xe59f1dd4, 0xe51f12b8 },   /* ldr r1,=W  -> ldr r1,=OK (0xc8710) */
        { 0xc9070, 0xe51f9968, 0xe59f9724 },   /* ldr r9,=OK -> ldr r9,=W  (0xc979c) */
    };
    if (g_modsize < 0xc97a0) return;
    for (int k = 0; k < 2; k++)
        if (rd32(g_modbase + p[k].off) != p[k].orig) { LOG("minigame patch: other build, skipped"); return; }
    for (int k = 0; k < 3; k++)
        if (rd32(g_modbase + q[k].off) != q[k].orig) { LOG("minigame patch: other build, skipped"); return; }
    for (int k = 0; k < 2; k++) wr32(g_modbase + p[k].off, p[k].repl);
    for (int k = 0; k < 3; k++) wr32(g_modbase + q[k].off, q[k].repl);
    LOG("minigame patch applied (D-pad/right stick move, A/RT swap, X speeds up)");
}

static void patch_turn_pitch(void)
{
    static const struct { uint32_t off; uint32_t orig[7]; uint32_t repl[7]; } site[2] = {
        /* Left:  ldr r0,[r4,#0x2b8]; ldr r1,[r0]; ldr r2,[r1,#0xc]; add r2,r2,r1; mov r1,r10; pop; bx r2
         * new:   ldr r0,[r4,#0x2b8]; mov r1,r10; mov r2,r4; pop; ldr pc,[pc,#-4]; .word thunk; nop */
        { 0xbf46c, { 0xe59402b8, 0xe5901000, 0xe591200c, 0xe0822001, 0xe1a0100a, 0xe8bd47f0, 0xe12fff12 },
                   { 0xe59402b8, 0xe1a0100a, 0xe1a02004, 0xe8bd47f0, 0xe51ff004, 0, 0xe1a00000 } },
        /* Right: ldr r0,[r4,#0x2b8]; ldr r1,[r0]; ldr r2,[r1,#0xc]; pop; add r2,r2,r1; mov r1,#0x140000; bx r2
         * new:   ldr r0,[r4,#0x2b8]; mov r1,#0x140000; mov r2,r4; pop; ldr pc,[pc,#-4]; .word thunk; nop */
        { 0xbf4dc, { 0xe59402b8, 0xe5901000, 0xe591200c, 0xe8bd47f0, 0xe0822001, 0xe3a01950, 0xe12fff12 },
                   { 0xe59402b8, 0xe3a01950, 0xe1a02004, 0xe8bd47f0, 0xe51ff004, 0, 0xe1a00000 } },
    };
    if (g_modsize < 0xbf500) return;
    for (int i = 0; i < 2; i++)
        for (int k = 0; k < 7; k++)
            if (rd32(g_modbase + site[i].off + 4 * k) != site[i].orig[k]) { LOG("turn patch: other build, skipped"); return; }
    uint32_t thunk = hle_fn("turn_keep_pitch", h_turn_keep_pitch);
    for (int i = 0; i < 2; i++)
        for (int k = 0; k < 7; k++)   /* a 0 in repl is the literal word loaded by "ldr pc, [pc, #-4]" */
            wr32(g_modbase + site[i].off + 4 * k, site[i].repl[k] ? site[i].repl[k] : thunk);
    LOG("turn patch applied (pitch kept while turning)");
}

int brew_app_load(const char *modpath)
{
    FILE *f = fopen(modpath, "rb");
    if (!f) { LOG("cannot open %s", modpath); return -1; }
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *file = (uint8_t *)malloc(fsz);
    if (fread(file, 1, fsz, f) != (size_t)fsz) { fclose(f); LOG("read error"); return -1; }
    fclose(f);
    if (memcmp(file + 8, "BREW", 4) != 0) { LOG("not a BREW relocatable module"); return -1; }
    uint32_t ro_off, ro_sz, rw_sz, zi_sz;
    memcpy(&ro_off, file + 0x18, 4);
    memcpy(&ro_sz, file + 0x1c, 4);
    memcpy(&rw_sz, file + 0x20, 4);
    memcpy(&zi_sz, file + 0x24, 4);
    uint32_t need = ro_off + ro_sz + rw_sz + zi_sz;
    if (need < (uint32_t)fsz) need = (uint32_t)fsz;
    need = (need + 0xfff) & ~0xfffu;

    g_helpers = brew_build_helpers();
    brew_shell_init();
    brew_display_init();

    extern void *rt_alloc_code(uint32_t size);
    g_modmem = (uint8_t *)rt_alloc_code(need + 64);
    if (!g_modmem) { LOG("no memory for module"); return -1; }
    g_modbase = (G(g_modmem) + 32 + 15) & ~15u;
    memcpy(H(g_modbase), file, fsz);
    g_modsize = (uint32_t)fsz;
    {
        snprintf(g_moddir, sizeof g_moddir, "%s", modpath);
        char *sl = strrchr(g_moddir, '/');
        if (sl) *sl = 0; else strcpy(g_moddir, ".");
    }
    free(file);
    wr32(g_modbase - 4, g_helpers);
    { extern uint32_t rt_mod_base, rt_mod_end; rt_mod_base = g_modbase + ro_off; rt_mod_end = g_modbase + need; }
    wr32(g_modbase - 8, 0);
    patch_gaze_recenter();
    patch_turn_pitch();
    patch_damage_hud();
    patch_menu();
    patch_minigame_keys();
    extern void rt_flush_code(uint32_t start, uint32_t size);
    rt_flush_code(g_modbase, need);
    LOG("module loaded at %08x (%ld bytes, RO %x RW %x ZI %x)", g_modbase, fsz, ro_sz, rw_sz, zi_sz);

    /* AEEMod_Load(IShell *, void *ph, IModule **) */
    uint32_t *pmod = (uint32_t *)gmalloc(4);
    uint32_t r = guest_call(g_modbase, 3, g_shell, g_helpers, G(pmod));
    rt_flush_code(g_modbase, need);
    g_module = *pmod;
    LOG("AEEMod_Load -> %d, IModule=%08x", r, g_module);
    if (r != 0 || !g_module) return -1;
    return 0;
}

/* Class IDs of the applet: retail builds check them, the prototype accepts any.
 * Candidates are 0x01xxxxxx values of the MIF that also occur in the module. */
static int app_class_candidates(uint32_t *out, int max)
{
    int n = 0;
    char path[600];
    snprintf(path, sizeof path, "%s/bio3d.mif", g_moddir);
    FILE *f = fopen(path, "rb");
    if (f) {
        uint8_t buf[16384];
        size_t len = fread(buf, 1, sizeof buf, f);
        fclose(f);
        for (size_t i = 0; i + 4 <= len && n < max; i++) {
            uint32_t v; memcpy(&v, buf + i, 4);
            if ((v >> 24) != 1 || v == 0x01000000u || (v & 0xffff0000u) == 0x01000000u) continue;
            int dup = 0;
            for (int k = 0; k < n; k++) if (out[k] == v) dup = 1;
            if (dup || !memmem(H(g_modbase), g_modsize, &v, 4)) continue;
            out[n++] = v;
        }
    }
    if (n < max) out[n++] = APP_CLSID;   /* prototype: any id works */
    return n;
}

int brew_app_start(void)
{
    uint32_t *pp = (uint32_t *)gmalloc(4);
    uint32_t vt = rd32(g_module);
    uint32_t cands[8];
    int nc = app_class_candidates(cands, 8);
    uint32_t r = 1, clsid = APP_CLSID;
    for (int i = 0; i < nc && (r != 0 || !*pp); i++) {
        clsid = cands[i];
        *pp = 0;
        r = guest_call(rd32(vt + 8), 4, g_module, g_shell, clsid, G(pp));
        LOG("IModule_CreateInstance(class %08x) -> %d", clsid, r);
    }
    g_applet = *pp;
    LOG("IModule_CreateInstance -> %d, IApplet=%08x", r, g_applet);
    if (r != 0 || !g_applet) return -1;
    /* AEEAppStart: error, clsApp, pDisplay, rc{x,y,dx,dy}(int16), pszArgs */
    uint8_t *as = (uint8_t *)gmalloc(32);
    uint32_t disp = rd32(g_applet + 0x14);
    memcpy(as + 4, &clsid, 4);
    memcpy(as + 8, &disp, 4);
    int16_t rc[4] = { 0, 0, SCREEN_W, SCREEN_H };
    memcpy(as + 12, rc, 8);
    uint32_t ok = brew_send_event(EVT_APP_START, 0, G(as));
    LOG("EVT_APP_START -> %u", ok);
    return ok ? 0 : -1;
}

void brew_app_stop(void)
{
    if (g_applet) brew_send_event(EVT_APP_STOP, 0, 0);
}

void brew_app_suspend(int suspend)
{
    if (!g_applet) return;
    if (suspend) brew_send_event(EVT_APP_SUSPEND, 0, 0);
    else brew_send_event(EVT_APP_RESUME, 0, 0);
}

/* Key auto-repeat like on the handsets: while a key is held, EVT_KEY is sent
 * again and again. The game turns/steps once per EVT_KEY (only walking forward
 * is a continuous state), so without repeats turning and walking back hardly work. */
#define MAX_HELD 16
static struct { uint32_t avk, next; int used; } g_held[MAX_HELD];
static uint32_t g_rep_delay = 0, g_rep_rate = 0;   /* off: the game does not need it */
void brew_set_key_repeat(int delay_ms, int rate_ms) { g_rep_delay = (uint32_t)delay_ms; g_rep_rate = rate_ms > 0 ? (uint32_t)rate_ms : 0; }

void brew_key(int down, uint32_t avk)
{
    uint32_t now = plat_time_ms();
    int i;
    if (avk >= 0xE000 && avk < 0xE080) g_keydown[avk - 0xE000] = (uint8_t)(down != 0);
    if (down) {
        brew_post_event(EVT_KEY_PRESS, avk, 0);
        brew_post_event(EVT_KEY, avk, 0);
        for (i = 0; i < MAX_HELD; i++) if (g_held[i].used && g_held[i].avk == avk) break;
        if (i == MAX_HELD) for (i = 0; i < MAX_HELD; i++) if (!g_held[i].used) break;
        if (i < MAX_HELD) { g_held[i].used = 1; g_held[i].avk = avk; g_held[i].next = now + (g_rep_delay ? g_rep_delay : g_rep_rate); }
    } else {
        for (i = 0; i < MAX_HELD; i++) if (g_held[i].used && g_held[i].avk == avk) g_held[i].used = 0;
        brew_post_event(EVT_KEY_RELEASE, avk, 0);
    }
}

static void key_repeat_tick(void)
{
    if (!g_rep_rate) return;
    uint32_t now = plat_time_ms();
    for (int i = 0; i < MAX_HELD; i++) {
        if (!g_held[i].used || (int32_t)(now - g_held[i].next) < 0) continue;
        brew_post_event(EVT_KEY, g_held[i].avk, KB_AUTOREPEAT);
        g_held[i].next += g_rep_rate;
        if ((int32_t)(now - g_held[i].next) > 0) g_held[i].next = now + g_rep_rate;  /* do not pile up */
    }
}

int brew_tick(void)
{
    key_repeat_tick();
    /* posted events */
    int n = g_evn;
    Ev q[MAX_EVQ];
    memcpy(q, g_evq, n * sizeof(Ev));
    g_evn = 0;
    for (int i = 0; i < n; i++) brew_send_event(q[i].evt, q[i].wp, q[i].dw);

    /* resumed callbacks */
    int nc = g_ncbs;
    uint32_t cbs[MAX_CBS];
    memcpy(cbs, g_cbs, nc * 4);
    g_ncbs = 0;
    for (int i = 0; i < nc; i++) {
        uint32_t pcb = cbs[i];
        uint32_t fn = rd32(pcb + 16), data = rd32(pcb + 20);
        wr32(pcb + 8, 0);
        if (fn) guest_call(fn, 1, data);
    }

    /* deferred calls */
    int nd = g_ndefer;
    uint32_t dq[MAX_DEFER][2];
    memcpy(dq, g_defer, sizeof(uint32_t) * 2 * nd);
    g_ndefer = 0;
    for (int i = 0; i < nd; i++) guest_call(dq[i][0], 1, dq[i][1]);

    /* timers: fire expired ones in expiry order */
    uint32_t now = plat_time_ms();
    for (;;) {
        int best = -1;
        for (int i = 0; i < MAX_TIMERS; i++)
            if (g_timers[i].used && (int32_t)(g_timers[i].expire - now) <= 0)
                if (best < 0 || (int32_t)(g_timers[i].expire - g_timers[best].expire) < 0) best = i;
        if (best < 0) break;
        Timer t = g_timers[best];
        g_timers[best].used = 0;
        if (t.fast && g_min_period) { uint32_t *last = pace_slot(t.pfn); if (last) *last = now ? now : 1; }
        brew_stat_timers++;
        guest_call(t.pfn, 1, t.user);
    }
    if (g_evn || g_ncbs || g_ndefer) return 0;
    int wait = 1000;
    now = plat_time_ms();
    for (int i = 0; i < MAX_HELD; i++)
        if (g_held[i].used && g_rep_rate) {
            int d = (int32_t)(g_held[i].next - now);
            if (d < wait) wait = d < 0 ? 0 : d;
        }
    for (int i = 0; i < MAX_TIMERS; i++)
        if (g_timers[i].used) {
            int d = (int32_t)(g_timers[i].expire - now);
            if (d < wait) wait = d < 0 ? 0 : d;
        }
    return wait;
}
