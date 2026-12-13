/*
 * ISoundPlayer emulation (class 0x01002000).
 * Slots verified from the game: 2 RegisterNotify, 4 Play, 5 Stop, 10 SetTempo,
 * 12 SetVolume, 13 GetVolume, 17 SetInfo(AEESoundPlayerInfo*).
 *
 * The game passes the raw sound data (QCP voice/effects or MIDI music). The data is
 * identified by an FNV-1a hash and the frontend plays the pre-converted file
 * assets/snd/s_<hash>.ogg / .mid (see tools/convert_sounds.py).
 * The timing is emulated here: after the real length of the sound the game's status
 * callback receives "play done" (the game waits for this at some points).
 */
#include "brew.h"
#ifndef EITEMBUSY
#define EITEMBUSY 32   /* AEEError.h: item busy */
#endif
#include <stdio.h>
#include <stdlib.h>

#define CB_PLAY    1      /* AEE_SOUNDPLAYER_PLAY_CB */
#define CB_VOLUME  4      /* AEE_SOUNDPLAYER_VOLUME_CB */
#define ST_DONE    14     /* status values 12 and 14 both mean "finished" for the game */

typedef struct {
    BObj base;
    uint32_t notify, user;
    uint32_t volume;
    uint32_t type, data, size;
    uint32_t playing;
    uint32_t volbuf;      /* guest buffer for the volume callback */
    int channel;
} Snd;

static int g_next_channel;

static uint32_t fnv1a(const uint8_t *p, uint32_t n)
{
    uint32_t h = 0x811c9dc5u;
    for (uint32_t i = 0; i < n; i++) { h ^= p[i]; h *= 0x01000193u; }
    return h;
}

static uint32_t g_snd_vtbl, g_done_fn, g_vol_fn;

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static uint32_t midi_var(const uint8_t **pp, const uint8_t *end)
{
    uint32_t v = 0;
    const uint8_t *p = *pp;
    while (p < end) { uint8_t b = *p++; v = (v << 7) | (b & 0x7f); if (!(b & 0x80)) break; }
    *pp = p;
    return v;
}

/* length of a standard MIDI file in ms (tempo map aware) */
static uint32_t midi_duration(const uint8_t *d, uint32_t len)
{
    if (len < 14 || memcmp(d, "MThd", 4)) return 0;
    uint32_t hl = be32(d + 4);
    int ntr = (d[10] << 8) | d[11];
    int16_t div = (int16_t)((d[12] << 8) | d[13]);
    enum { MAXT = 256 };
    uint32_t tt[MAXT], tv[MAXT]; int nt = 0;
    uint32_t maxtick = 0;
    const uint8_t *p = d + 8 + hl, *end = d + len;
    for (int t = 0; t < ntr && p + 8 <= end; t++) {
        uint32_t clen = be32(p + 4);
        const uint8_t *q = p + 8, *qe = q + clen;
        if (qe > end) qe = end;
        if (memcmp(p, "MTrk", 4)) { p = qe; continue; }
        uint32_t tick = 0; uint8_t run = 0;
        while (q < qe) {
            tick += midi_var(&q, qe);
            if (q >= qe) break;
            uint8_t st = *q;
            if (st & 0x80) q++; else st = run;
            if (st == 0xff) {
                if (q >= qe) break;
                uint8_t type = *q++;
                uint32_t l = midi_var(&q, qe);
                if (type == 0x51 && l == 3 && q + 3 <= qe && nt < MAXT) {
                    tt[nt] = tick; tv[nt] = ((uint32_t)q[0] << 16) | (q[1] << 8) | q[2]; nt++;
                }
                if (type == 0x2f) { q = qe; break; }
                q += l;
            } else if (st == 0xf0 || st == 0xf7) {
                uint32_t l = midi_var(&q, qe); q += l;
            } else {
                run = st;
                int n = ((st & 0xf0) == 0xc0 || (st & 0xf0) == 0xd0) ? 1 : 2;
                q += n;
            }
        }
        if (tick > maxtick) maxtick = tick;
        p = qe;
    }
    if (div < 0) {
        int fps = -(div >> 8), tpf = div & 0xff;
        if (fps <= 0 || tpf <= 0) return 0;
        return (uint32_t)((uint64_t)maxtick * 1000 / (fps * tpf));
    }
    if (div == 0) return 0;
    /* sort tempo events by tick (insertion sort, small) */
    for (int i = 1; i < nt; i++)
        for (int j = i; j > 0 && tt[j] < tt[j - 1]; j--) {
            uint32_t a = tt[j]; tt[j] = tt[j - 1]; tt[j - 1] = a;
            a = tv[j]; tv[j] = tv[j - 1]; tv[j - 1] = a;
        }
    double us = 0; uint32_t last = 0, tempo = 500000;
    for (int i = 0; i < nt && tt[i] < maxtick; i++) {
        us += (double)(tt[i] - last) * tempo / div;
        last = tt[i]; tempo = tv[i];
    }
    us += (double)(maxtick - last) * tempo / div;
    return (uint32_t)(us / 1000.0);
}

/* length of a QCP (Qualcomm PureVoice) file in ms */
static uint32_t qcp_duration(const uint8_t *d, uint32_t len)
{
    if (len < 12 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "QLCM", 4)) return 0;
    uint32_t p = 12, datasz = 0, packets = 0, pktsize = 0;
    while (p + 8 <= len) {
        uint32_t cl = le32(d + p + 4);
        const uint8_t *c = d + p + 8;
        if (!memcmp(d + p, "vrat", 4) && cl >= 8) packets = le32(c + 4);
        else if (!memcmp(d + p, "fmt ", 4) && cl >= 0x60) pktsize = c[0x56] | (c[0x57] << 8);
        else if (!memcmp(d + p, "data", 4)) datasz = cl;
        p += 8 + cl + (cl & 1);
    }
    if (!packets && pktsize) packets = datasz / pktsize;
    if (!packets) packets = datasz / 35;
    return packets * 20; /* 20 ms per packet */
}

static uint32_t wav_duration(const uint8_t *d, uint32_t len)
{
    if (len < 44 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) return 0;
    uint32_t p = 12, rate = 0, datasz = 0;
    while (p + 8 <= len) {
        uint32_t cl = le32(d + p + 4);
        if (!memcmp(d + p, "fmt ", 4) && cl >= 16) rate = le32(d + p + 8 + 8);
        else if (!memcmp(d + p, "data", 4)) datasz = cl;
        p += 8 + cl + (cl & 1);
    }
    return rate ? (uint32_t)((uint64_t)datasz * 1000 / rate) : 0;
}

static uint32_t sound_duration(Snd *s)
{
    if (!s->data || !s->size) return 300;
    const uint8_t *d = (const uint8_t *)H(s->data);
    uint32_t ms = midi_duration(d, s->size);
    if (!ms) ms = qcp_duration(d, s->size);
    if (!ms) ms = wav_duration(d, s->size);
    if (!ms) ms = 500;
    return ms;
}

static uint64_t s_addref(uint32_t *a) { BObj *o = (BObj *)H(a[0]); return RET(++o->refs); }
static uint64_t s_release(uint32_t *a)
{
    Snd *s = (Snd *)H(a[0]);
    if (s->base.refs == 0) return 0;
    if (--s->base.refs == 0) {
        s->playing = 0;
        brew_cancel_timer(g_done_fn, a[0]);
        s->notify = 0;
        plat_sound_stop(s->channel);
        return 0;
    }
    return RET(s->base.refs);
}
static uint64_t s_regnotify(uint32_t *a) { Snd *s = (Snd *)H(a[0]); s->notify = a[1]; s->user = a[2]; return 0; }

/* timer: playback finished */
static uint64_t s_done(uint32_t *a)
{
    Snd *s = (Snd *)H(a[0]);
    if (!s->playing) return 0;
    s->playing = 0;
    if (s->notify) guest_call(s->notify, 4, s->user, CB_PLAY, ST_DONE, 0);
    return 0;
}
/* timer: report volume */
static uint64_t s_volcb(uint32_t *a)
{
    Snd *s = (Snd *)H(a[0]);
    if (!s->volbuf) s->volbuf = G(gmalloc(8));
    wr16(s->volbuf, (uint16_t)s->volume);
    if (s->notify) guest_call(s->notify, 4, s->user, CB_VOLUME, 0, s->volbuf);
    return 0;
}

static uint64_t s_set(uint32_t *a)
{
    /* Set(po, AEESoundPlayerInput type, const void *pData) */
    Snd *s = (Snd *)H(a[0]);
    if (s->playing) return RET(EITEMBUSY);
    s->type = a[1]; s->data = a[2]; s->size = a[2] ? gmalloc_size(H(a[2])) : 0;
    return RET(SUCCESS);
}
static uint64_t s_setinfo(uint32_t *a)
{
    /* AEESoundPlayerInfo { uint8 eInput; void *pData; uint32 dwSize; }
     * Like on the handsets a playing player refuses new data (EITEMBUSY). The game relies on
     * it: it requests looping cutscene music every frame and only restarts it if SetInfo works. */
    Snd *s = (Snd *)H(a[0]);
    if (s->playing) return RET(EITEMBUSY);
    uint32_t p = a[1];
    if (p) { s->type = U8(p); s->data = rd32(p + 4); s->size = rd32(p + 8); }
    return RET(SUCCESS);
}
static uint64_t s_play(uint32_t *a)
{
    if (getenv("SNDTRACE")) { extern uint32_t rt_caller_lr, rt_mod_base; LOG("Play from %06x t=%u obj=%08x", rt_caller_lr - rt_mod_base + 0x200, plat_time_ms(), a[0]); }
    Snd *s = (Snd *)H(a[0]);
    uint32_t ms = sound_duration(s);
    s->playing = 1;
    brew_set_timer(ms, g_done_fn, a[0]);
    if (s->data && s->size) {
        const uint8_t *d = (const uint8_t *)H(s->data);
        int midi = s->size >= 4 && !memcmp(d, "MThd", 4);
        char name[32];
        snprintf(name, sizeof name, "s_%08x.%s", fnv1a(d, s->size), midi ? "mid" : "ogg");
        if (rt_verbose) LOG("ISoundPlayer_Play: %s (%u bytes, %u ms)", name, s->size, ms);
        plat_sound_play(s->channel, name, (int)s->volume);
    }
    return 0;
}
static uint64_t s_stop(uint32_t *a)
{
    if (getenv("SNDTRACE")) { extern uint32_t rt_caller_lr, rt_mod_base; static uint32_t last; if (rt_caller_lr != last) { LOG("Stop from %06x", rt_caller_lr - rt_mod_base + 0x200); last = rt_caller_lr; } }
    Snd *s = (Snd *)H(a[0]);
    s->playing = 0;
    brew_cancel_timer(g_done_fn, a[0]);
    plat_sound_stop(s->channel);
    return 0;
}
static uint64_t s_ok(uint32_t *a) { (void)a; return RET(SUCCESS); }
static uint64_t s_setvolume(uint32_t *a)
{
    Snd *s = (Snd *)H(a[0]);
    s->volume = a[1] & 0xffff;
    plat_sound_volume(s->channel, (int)s->volume);
    return 0;
}
static uint64_t s_getvolume(uint32_t *a) { brew_set_timer(0, g_vol_fn, a[0]); return 0; }

uint32_t brew_new_soundplayer(uint32_t clsid)
{
    if (!g_snd_vtbl) {
        static HleSlot s[40];
        int k = 0;
        s[k++] = (HleSlot){ 0, s_addref, "AddRef" };
        s[k++] = (HleSlot){ 1, s_release, "Release" };
        s[k++] = (HleSlot){ 2, s_regnotify, "RegisterNotify" };
        s[k++] = (HleSlot){ 3, s_set, "Set" };
        s[k++] = (HleSlot){ 4, s_play, "Play" };
        s[k++] = (HleSlot){ 5, s_stop, "Stop" };
        s[k++] = (HleSlot){ 12, s_setvolume, "SetVolume" };
        s[k++] = (HleSlot){ 13, s_getvolume, "GetVolume" };
        s[k++] = (HleSlot){ 17, s_setinfo, "SetInfo" };
        static const int okslots[] = { 6, 7, 8, 9, 10, 11, 14, 15, 16, 18, 19, 20 };
        static char names[16][16];
        for (unsigned i = 0; i < sizeof okslots / sizeof okslots[0]; i++) {
            snprintf(names[i], sizeof names[i], "m%d", okslots[i]);
            s[k++] = (HleSlot){ okslots[i], s_ok, names[i] };
        }
        s[k] = (HleSlot){ 0, NULL, NULL };
        g_snd_vtbl = hle_vtbl("ISoundPlayer", s, 32);
        g_done_fn = hle_fn("SoundPlayer_Done", s_done);
        g_vol_fn = hle_fn("SoundPlayer_VolumeCB", s_volcb);
    }
    Snd *s = (Snd *)bobj_new(g_snd_vtbl, sizeof(Snd), clsid);
    s->volume = 50;
    s->channel = g_next_channel++ & 15;
    return G(s);
}
