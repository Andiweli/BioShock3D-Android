/* Test harness: runs the game in interpreter mode on the build machine */
#include "../app/src/main/cpp/brew/brew.h"
#include "../app/src/main/cpp/brew/cpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <time.h>
#include <unistd.h>

extern Cpu g_cpu;
static struct timespec t0;
static uint32_t wall_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000);
}
uint32_t wall_ms_pub(void);
/* SLOWAT=<ms> SCALE=<n>: after SLOWAT ms the game clock runs n times slower (simulates a fast CPU) */
uint32_t wall_ms_pub(void) { return wall_ms(); }
uint32_t plat_time_ms(void)
{
    static int init; static uint32_t at, scale;
    if (!init) { init = 1; at = getenv("SLOWAT") ? (uint32_t)atoi(getenv("SLOWAT")) : 0xffffffffu; scale = getenv("SCALE") ? (uint32_t)atoi(getenv("SCALE")) : 1; }
    static uint32_t off; static int oinit;
    if (!oinit) { oinit = 1; off = getenv("T0OFF") ? (uint32_t)strtoul(getenv("T0OFF"), NULL, 10) : 0; }
    uint32_t w = wall_ms();
    if (w <= at) return w + off;
    return at + (w - at) / scale + off;
}
void plat_play_sound(int id, const char *name) { (void)id; (void)name; }
void plat_sound_play(int ch, const char *name, int vol)
{
    char p[512]; snprintf(p, sizeof p, "/home/claude/proj/app/src/main/assets/snd/%s", name);
    FILE *f = fopen(p, "rb");
    LOG("SOUND ch%d play %s vol %d %s", ch, name, vol, f ? "(asset ok)" : "(ASSET MISSING)");
    if (f) fclose(f);
}
void plat_sound_stop(int ch) { (void)ch; }
void plat_sound_volume(int ch, int vol) { (void)ch; (void)vol; }
static int frames = 0;
/* lightweight call ring for the dark-frame analysis (RING=1) */
static char g_ring[4096][72]; static int g_ringpos, g_frame_mark[64];
static void ring_hook(const char *name, const uint32_t *a)
{
    if (!strncmp(name, "Helper", 6) || !strncmp(name, "IImage_SetParm", 14) || !strncmp(name, "IHeap", 5)) return;
    snprintf(g_ring[g_ringpos++ & 4095], 72, "%s %x %x %x", name, a[1], a[2], a[3]);
}
static void ring_dump(int frames_back)
{
    int start = g_frame_mark[(frames - frames_back) & 63];
    for (int i = start; i < g_ringpos; i++) LOG("   ring: %s", g_ring[i & 4095]);
}
void plat_present(const uint16_t *pix, int w, int h, int pitch)
{
    { extern void (*rt_trace_hook)(const char *, const uint32_t *); static int init;
      if (!init) { init = 1; if (getenv("RING")) rt_trace_hook = ring_hook; } }
    { extern uint32_t wall_ms_pub(void); static int ps = -1, at;
      if (ps < 0) { ps = getenv("PRESENTSLEEP") ? atoi(getenv("PRESENTSLEEP")) : 0; at = getenv("SLEEPAT") ? atoi(getenv("SLEEPAT")) : 0; }
      if (ps > 0 && wall_ms_pub() > (uint32_t)at) usleep(ps * 1000); }
    frames++;
    if (getenv("FRAMELOG")) {   /* log dark frames and the frames around them */
        extern uint32_t wall_ms_pub(void);
        static int prevdark, nsaved; static uint16_t prev[320 * 240]; static int havePrev;
        long sum = 0;
        for (int y = 0; y < h; y += 2) {
            const uint16_t *row = (const uint16_t *)((const uint8_t *)pix + y * pitch);
            for (int x = 0; x < w; x += 2) { uint16_t c = row[x]; sum += ((c >> 11) << 3) + (((c >> 5) & 63) << 2) + ((c & 31) << 3); }
        }
        int avg = (int)(sum / ((w / 2) * (h / 2) * 3));
        int dark = avg < 4;
        if (getenv("FRAMEWIN")) { int a0 = 0, a1 = 0; sscanf(getenv("FRAMEWIN"), "%d-%d", &a0, &a1); uint32_t t = wall_ms_pub();
            if (t >= (uint32_t)a0 && t <= (uint32_t)a1) { LOG("FW t=%u n=%d avg=%d", t, frames, avg);
                char fn[64]; snprintf(fn, sizeof fn, "/tmp/fw_%05d.ppm", frames); FILE *f = fopen(fn, "wb");
                if (f) { fprintf(f, "P6\n%d %d\n255\n", w, h); for (int y = 0; y < h; y++) { const uint16_t *row = (const uint16_t *)((const uint8_t *)pix + y * pitch); for (int x = 0; x < w; x++) { uint16_t c = row[x]; uint8_t rgb[3] = { (uint8_t)((c >> 11) << 3), (uint8_t)(((c >> 5) & 63) << 2), (uint8_t)((c & 31) << 3) }; fwrite(rgb, 1, 3, f); } } fclose(f); } } }
        if (dark != prevdark) {
            LOG("FRAME t=%u n=%d avg=%d %s", wall_ms_pub(), frames, avg, dark ? "DARK START" : "dark end");
            if (getenv("RING") && wall_ms_pub() > (uint32_t)atoi(getenv("RING"))) ring_dump(4);
            if (dark && getenv("DARKDUMP") && wall_ms_pub() > (uint32_t)atoi(getenv("DARKDUMP"))) {
                FILE *f = fopen("/tmp/darkframe.raw", "wb");
                if (f) { for (int y = 0; y < h; y++) fwrite((const uint8_t *)pix + y * pitch, 2, w, f); fclose(f); }
            }
            if (nsaved < 12) {   /* save frame before the change and the changed frame */
                char fn[64];
                if (havePrev) { snprintf(fn, sizeof fn, "/tmp/fl_%02d_before.ppm", nsaved); FILE *f = fopen(fn, "wb"); if (f) { fprintf(f, "P6\n%d %d\n255\n", w, h); for (int i = 0; i < w * h; i++) { uint16_t c = prev[i]; uint8_t rgb[3] = { (uint8_t)((c >> 11) << 3), (uint8_t)(((c >> 5) & 63) << 2), (uint8_t)((c & 31) << 3) }; fwrite(rgb, 1, 3, f); } fclose(f); } }
                nsaved++;
            }
            prevdark = dark;
        }
        for (int y = 0; y < h && w <= 320 && h <= 240; y++) memcpy(prev + y * w, (const uint8_t *)pix + y * pitch, w * 2);
        havePrev = 1;
    }
    g_frame_mark[frames & 63] = g_ringpos;
    static int snapidx;
    if (getenv("SNAPAT")) {   /* SNAPAT=ms1,ms2,... : save one frame at each wall time */
        extern uint32_t wall_ms_pub(void);
        char tmp[256]; snprintf(tmp, sizeof tmp, "%s", getenv("SNAPAT"));
        int k = 0; uint32_t now = wall_ms_pub();
        for (char *t = strtok(tmp, ","); t; t = strtok(NULL, ","), k++)
            if (k == snapidx && now >= (uint32_t)atoi(t)) {
                char fn[64]; snprintf(fn, sizeof fn, "%s%d.ppm", getenv("SNAPPFX") ? getenv("SNAPPFX") : "/tmp/snap_", k); snapidx++;
                FILE *f = fopen(fn, "wb"); fprintf(f, "P6 %d %d 255\n", w, h);
                for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                    uint16_t p = *(const uint16_t *)((const uint8_t *)pix + y * pitch + x * 2);
                    uint8_t rgb[3] = { (uint8_t)((p >> 11) << 3), (uint8_t)(((p >> 5) & 63) << 2), (uint8_t)((p & 31) << 3) };
                    fwrite(rgb, 1, 3, f);
                }
                fclose(f);
                break;
            }
        return;
    }
    if (frames % 25 != 1) return;
    char fn[64];
    snprintf(fn, sizeof fn, "/tmp/frame_%04d.ppm", frames);
    FILE *f = fopen(fn, "wb");
    fprintf(f, "P6 %d %d 255\n", w, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint16_t p = *(const uint16_t *)((const uint8_t *)pix + y * pitch + x * 2);
            uint8_t rgb[3] = { (uint8_t)((p >> 11) << 3), (uint8_t)(((p >> 5) & 63) << 2), (uint8_t)((p & 31) << 3) };
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

#include <signal.h>
extern uint32_t rt_mod_base;
static void on_segv(int sig)
{
    fprintf(stderr, "SIGNAL %d: guest pc=%08x (mod+%06x) T=%d\n", sig, g_cpu.r[15], g_cpu.r[15] - rt_mod_base, g_cpu.t);
    for (int i = 0; i < 16; i++) fprintf(stderr, "r%d=%08x%s", i, g_cpu.r[i], (i % 4 == 3) ? "\n" : " ");
    fprintf(stderr, "lr=mod+%06x  last fn=%s\n", g_cpu.r[14] - rt_mod_base, rt_fn_name(rt_current_fn()));
    _exit(1);
}
extern uint32_t cpu_watch_lo, cpu_watch_hi, cpu_cur_pc, cpu_bp, cpu_bp_r0;
static uint32_t whits[4096][2]; static int nwhits;
void cpu_watch_hit(uint32_t a)
{
    for (int i = 0; i < nwhits; i++) if (whits[i][0] == a && whits[i][1] == cpu_cur_pc) return;
    if (nwhits < 4096) { whits[nwhits][0] = a; whits[nwhits][1] = cpu_cur_pc; nwhits++; }
}
static uint32_t bph[512][2]; static int nbph;
static int g_msglog;
extern uint32_t wall_ms_pub(void);
static int g_msgid;
void cpu_bp2_hit(uint32_t lr, uint32_t r1)
{
    if (g_msgid) { extern uint32_t rt_mod_base; static uint32_t lastk, lastt; uint32_t k = (lr << 8) ^ r1;
        if (k != lastk || wall_ms_pub() - lastt > 2000) { LOG("PMSG t=%u id=%02x from %06x", wall_ms_pub(), r1, lr - rt_mod_base + 0x200); lastk = k; lastt = wall_ms_pub(); } return; }
    if (g_msglog) { extern uint32_t rt_mod_base; uint8_t t = *(uint8_t *)(uintptr_t)(r1 + 8);
        static uint32_t last; uint32_t key = (lr << 8) | t; if (key != last) { LOG("MSG t=%u type=%02x from %06x", wall_ms_pub(), t, lr - rt_mod_base + 0x200); last = key; } return; }
    for (int i = 0; i < nbph; i++) if (bph[i][0] == lr && bph[i][1] == r1) return;
    if (nbph < 512) { bph[nbph][0] = lr; bph[nbph][1] = r1; nbph++; }
}
extern uint32_t cpu_bp2, cpu_bp3;
/* BP3=<file offset>: log registers at that address (at most every 500 ms, with hit counter) */
void cpu_bp3_hit(Cpu *c)
{
    static uint32_t last, hits; extern uint32_t rt_mod_base;
    hits++;
    uint32_t now = wall_ms_pub();
    if (now - last < 500) return;
    last = now;
    LOG("BP3 t=%u hits=%u r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x lr=%06x", now, hits, c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[14] - rt_mod_base + 0x200);
    if (getenv("BP3SM")) { uint32_t o = c->r[0]; LOG("   state21c=%u 21d=%u timer224=%d 1fc=%d 2c4=%08x", *(uint8_t *)(uintptr_t)(o + 0x21c), *(uint8_t *)(uintptr_t)(o + 0x21d), *(int32_t *)(uintptr_t)(o + 0x224), *(int32_t *)(uintptr_t)(o + 0x1fc), *(uint32_t *)(uintptr_t)(o + 0x2c4)); }
}
int main(int argc, char **argv)
{
    signal(SIGSEGV, on_segv); signal(SIGBUS, on_segv);
    mallopt(M_MMAP_MAX, 0);
    mallopt(M_TOP_PAD, 64 << 20);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    const char *dir = argc > 1 ? argv[1] : "/home/claude/b28/arm";
    int seconds = argc > 2 ? atoi(argv[2]) : 5;
    rt_init(RT_MODE_INTERP);
    if (getenv("V")) rt_verbose = atoi(getenv("V"));
    if (getenv("SCREEN")) { int w = 0, h = 0; sscanf(getenv("SCREEN"), "%dx%d", &w, &h); brew_set_screen(w, h); }
    if (getenv("TURNSCALE")) brew_set_turn_scale(atoi(getenv("TURNSCALE")));
    brew_files_init(dir);
    brew_set_frame_limit(getenv("FPS") ? atoi(getenv("FPS")) : 0);
    brew_diag = getenv("DIAG") ? 1 : 0;
    brew_set_key_repeat(0, getenv("KEYREP") ? atoi(getenv("KEYREP")) : 0);
    char mod[512];
    snprintf(mod, sizeof mod, "%s/bio3d.mod", dir);
    if (brew_app_load(mod)) return 1;
    if (getenv("COVALL")) { extern uint8_t *cpu_cov; extern uint32_t cpu_cov_base, cpu_cov_size; extern uint32_t rt_mod_base;
        cpu_cov_base = rt_mod_base; cpu_cov_size = 0x12f000; cpu_cov = calloc(cpu_cov_size / 2, 1); }
    if (getenv("BP3")) { extern uint32_t rt_mod_base; cpu_bp3 = rt_mod_base + (uint32_t)strtoul(getenv("BP3"), NULL, 16) - 0x200; }
    if (getenv("MSGID")) { extern uint32_t rt_mod_base; g_msgid = 1; cpu_bp2 = rt_mod_base + (uint32_t)strtoul(getenv("MSGID"), NULL, 16) - 0x200; }
    if (getenv("MSGBP")) { extern uint32_t rt_mod_base; g_msglog = 1; cpu_bp2 = rt_mod_base + (uint32_t)strtoul(getenv("MSGBP"), NULL, 16) - 0x200; }
    if (brew_app_start()) { LOG("start failed"); }
    uint32_t end = wall_ms() + seconds * 1000;
    /* scripted keys: KEYS="5000:e035,6000:e032" (ms:avk hex) */
    uint32_t kt[64], kc[64], kd[64]; int nk = 0, ki = 0, kdown = -1; uint32_t kup = 0;
    if (getenv("KEYS")) {
        char *ks = strdup(getenv("KEYS"));
        for (char *t = strtok(ks, ","); t && nk < 64; t = strtok(NULL, ",")) {
            kt[nk] = (uint32_t)atoi(t); char *c = strchr(t, ':'); kc[nk] = c ? (uint32_t)strtoul(c + 1, NULL, 16) : 0; char *c2 = c ? strchr(c + 1, ':') : NULL; kd[nk] = c2 ? (uint32_t)atoi(c2 + 1) : 150; nk++;
        }
    }
    extern uint8_t *cpu_cov; extern uint32_t cpu_cov_base, cpu_cov_size; extern uint32_t rt_mod_base;
    int kcov_done = 0; uint32_t kcov_at = getenv("KCOV") ? (uint32_t)atoi(getenv("KCOV")) : 0;
    while (wall_ms() < end && !brew_exit_requested) {
        if (kcov_at && !kcov_done && wall_ms() >= kcov_at) {
            kcov_done = 1;
            uint32_t keys[] = { 0xE023, 0xE027, 0xE029, 0xE0FF };
            cpu_cov_base = rt_mod_base; cpu_cov_size = 0x12f000;
            cpu_bp = rt_mod_base + 0x4812c - 0x200;
            brew_send_event(EVT_KEY, 0xE0FE, 0); brew_send_event(EVT_KEY_RELEASE, 0xE0FE, 0);
            if (getenv("PRE2")) { brew_send_event(EVT_KEY, 0xE023, 0); { uint32_t t1 = wall_ms() + 500; while (wall_ms() < t1) { brew_tick(); usleep(3000); } }
                brew_send_event(EVT_KEY_RELEASE, 0xE023, 0); { uint32_t t1 = wall_ms() + 3000; while (wall_ms() < t1) { brew_tick(); usleep(3000); } } }
            brew_send_event(EVT_KEY, 0xE021, 0); brew_send_event(EVT_KEY_RELEASE, 0xE021, 0);
            uint32_t im = cpu_bp_r0; LOG("input manager at %08x", im);
            cpu_watch_lo = im; cpu_watch_hi = im + 0x300;
            cpu_bp2 = rt_mod_base + 0x2d37c - 0x200;
            { uint32_t t1 = wall_ms() + 600; while (wall_ms() < t1) { brew_tick(); usleep(3000); } }
            for (int i = 0; i < nwhits; i++) LOG("W off=%03x pc=%06x", whits[i][0] - im, whits[i][1] - rt_mod_base + 0x200);
            nwhits = 0; cpu_watch_lo = cpu_watch_hi = 0;
            for (int i = 0; i < nbph; i++) LOG("ISKEY caller=%06x key=%04x", bph[i][0] - rt_mod_base + 0x200, bph[i][1]);
            cpu_bp2 = 0;
            for (int k = 0; k < 4; k++) {
                for (int ph = 0; ph < 2; ph++) {
                    cpu_cov = calloc(cpu_cov_size / 2, 1);
                    if (ph == 0) brew_send_event(EVT_KEY, keys[k], 0);
                    else { uint32_t t1 = wall_ms() + 400; while (wall_ms() < t1) { brew_tick(); usleep(3000); } }
                    char fn[64]; snprintf(fn, sizeof fn, "/tmp/cov_%04x_%d.bin", keys[k], ph);
                    FILE *f = fopen(fn, "wb"); fwrite(cpu_cov, 1, cpu_cov_size / 2, f); fclose(f);
                    free(cpu_cov); cpu_cov = NULL;
                }
                brew_send_event(EVT_KEY_RELEASE, keys[k], 0);
                for (int t = 0; t < 3; t++) brew_tick();
            }
            LOG("KCOV done");
        }
        uint32_t now = wall_ms();
        if (getenv("PDUMP")) {
            static int armed; static uint32_t lastd;
            if (!armed) { cpu_bp = rt_mod_base + (getenv("PBP") ? (uint32_t)strtoul(getenv("PBP"), NULL, 16) : 0xa4d68) - 0x200; cpu_bp_r0 = 0; armed = 1; }
            { static int forced; if (!forced && cpu_bp_r0 && getenv("FORCE233") && now >= (uint32_t)atoi(getenv("FORCE233"))) { forced = 1; *(uint8_t *)(uintptr_t)(cpu_bp_r0 + 0x233) = 1; LOG("FORCED st233=1"); } }
            if (cpu_bp_r0 && getenv("PCAM")) { static uint32_t lc; if (now - lc >= 200) { lc = now;
                uint32_t cam = *(uint32_t *)(uintptr_t)(cpu_bp_r0 + 0x2b8);
                if (cam) LOG("PCAM t=%u fwd_bc=%d pitch48=%d yaw278=%d", now, *(int32_t *)(uintptr_t)(cam + 0xbc), *(int32_t *)(uintptr_t)(cam + 0x48), *(int32_t *)(uintptr_t)(cpu_bp_r0 + 0x278)); } }
            if (cpu_bp_r0 && getenv("PWATCH")) {   /* PWATCH="t1,t2": dump player words */
                static const char *pw = (const char *)-1; if (pw == (const char *)-1) pw = getenv("PWATCH");
                if (pw && *pw && now >= (uint32_t)atoi(pw)) {
                    static char b[16384]; int n = 0;
                    for (uint32_t off = 0; off < 0x800; off += 4) n += snprintf(b + n, sizeof b - n, "%x:%d ", off, (int32_t)*(uint32_t *)(uintptr_t)(cpu_bp_r0 + off));
                    fprintf(stderr, "PW t=%u %s\n", now, b); fprintf(stdout, "PW t=%u %s\n", now, b);
                    pw = strchr(pw, ','); if (pw) pw++;
                }
            }
            if (cpu_bp_r0 && getenv("PTELE")) {    /* PTELE="t:off:x:y:z[:yaw]" one-shot write */
                static int done; const char *pt = getenv("PTELE");
                if (!done && now >= (uint32_t)atoi(pt)) { done = 1; unsigned off; int x, y, z, yw = 0x7fffffff;
                    if (sscanf(strchr(pt, ':') + 1, "%x:%d:%d:%d:%d", &off, &x, &y, &z, &yw) >= 4) {
                        *(int32_t *)(uintptr_t)(cpu_bp_r0 + off) = x; *(int32_t *)(uintptr_t)(cpu_bp_r0 + off + 4) = y; *(int32_t *)(uintptr_t)(cpu_bp_r0 + off + 8) = z;
                        if (yw != 0x7fffffff) *(int32_t *)(uintptr_t)(cpu_bp_r0 + 0x278) = yw;
                        LOG("PTELE off=%x -> %d %d %d", off, x, y, z); } } }
            if (cpu_bp_r0 && now - lastd >= 1000) {
                lastd = now; uint32_t o = cpu_bp_r0; char b[512]; int n = 0;
                n += snprintf(b + n, sizeof b - n, "st233=%u st232=%u st234=%u ", *(uint8_t *)(uintptr_t)(o + 0x233), *(uint8_t *)(uintptr_t)(o + 0x232), *(uint8_t *)(uintptr_t)(o + 0x234));
                for (uint32_t off = 0x330; off <= 0x340; off += 4) n += snprintf(b + n, sizeof b - n, "%x:%d ", off, (int32_t)*(uint32_t *)(uintptr_t)(o + off));
                n += snprintf(b + n, sizeof b - n, "3fc:%d 1f0:%d", (int32_t)*(uint32_t *)(uintptr_t)(o + 0x3fc), (int32_t)*(uint32_t *)(uintptr_t)(o + 0x1f0));
                LOG("P @%u obj=%08x %s", now / 1000, o, b);
            }
        }
        if (getenv("G108")) { static uint32_t lg; static int lastv = -12345; if (brew_app_instance() && now - lg >= 1000) { lg = now;
            uint32_t game = *(uint32_t *)(uintptr_t)(brew_app_instance() + 0x20);
            if (game) { int v = *(int32_t *)(uintptr_t)(game + 0x108); if (v != lastv) { LOG("G108 t=%u value=%d", now, v); lastv = v; } } } }
        if (getenv("TRACEWIN")) { static int a0 = -1, a1, base; extern int rt_verbose;
            if (a0 < 0) { sscanf(getenv("TRACEWIN"), "%d-%d", &a0, &a1); base = rt_verbose; }
            rt_verbose = (now >= (uint32_t)a0 && now <= (uint32_t)a1) ? 3 : base; }
        { static int f108; if (!f108 && getenv("FORCE108") && now >= (uint32_t)atoi(getenv("FORCE108"))) { f108 = 1;
            uint32_t game = *(uint32_t *)(uintptr_t)(brew_app_instance() + 0x20); LOG("FORCE108 game=%08x old=%d", game, *(int32_t *)(uintptr_t)(game + 0x108)); *(int32_t *)(uintptr_t)(game + 0x108) = 1; } }
        { static int done; if (!done && getenv("SUSPAT") && now >= (uint32_t)atoi(getenv("SUSPAT"))) { done = 1; LOG("SUSPEND/RESUME"); brew_app_suspend(1); brew_tick(); brew_app_suspend(0); } }
        /* key value 0xAAAABBBB = two keys at once (like the D-pad mapping) */
        if (kdown >= 0 && now >= kup) { brew_key(0, kc[kdown] & 0xffff); if (kc[kdown] >> 16) brew_key(0, kc[kdown] >> 16); kdown = -1; }
        if (kdown < 0 && ki < nk && now >= kt[ki]) { brew_key(1, kc[ki] & 0xffff); if (kc[ki] >> 16) brew_key(1, kc[ki] >> 16); LOG("KEY %x", kc[ki]); kdown = ki; kup = now + kd[ki]; ki++; }
        int w = brew_tick();
        if (getenv("STATS")) {
            static uint32_t ls, f0, t0, e0;
            if (now - ls >= 3000) {
                if (ls) LOG("stats @%us: %u frames, %u timers, %u events in 3 s", now / 1000, brew_stat_frames - f0, brew_stat_timers - t0, brew_stat_events - e0);
                ls = now; f0 = brew_stat_frames; t0 = brew_stat_timers; e0 = brew_stat_events;
            }
        }
        if (w > 0) usleep((w > 10 ? 10 : w) * 1000);
    }
    if (getenv("COVALL")) { extern uint8_t *cpu_cov; extern uint32_t cpu_cov_size; FILE *f = fopen("/tmp/covall.bin", "wb"); fwrite(cpu_cov, 1, cpu_cov_size / 2, f); fclose(f); }
    extern void rt_dump_stats(void);
    rt_dump_stats();
    LOG("instructions: %llu, unaligned: %u, lowpage: %u, frames: %d", (unsigned long long)g_cpu.icount, cpu_unaligned_count, cpu_lowpage_hits, frames);
    return 0;
}
