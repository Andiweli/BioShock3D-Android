/*
 * Android frontend for the BREW compatibility runtime.
 * Java class: NativeBridge (package: see JNI_PKG_PATH)
 */
#include <jni.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <android/log.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../brew/brew.h"

/* Java package of the app (JNI function names and class path) - the only line that differs
 * between the app projects */
#define JNI_PKG_PATH "com/ast/bioshock3dhd"
#define JNI_FN(name) Java_com_ast_bioshock3dhd_NativeBridge_##name


#define TAG "BREW"

#ifndef BREW_VERSION_CODE
#define BREW_VERSION_CODE 0
#endif

static JavaVM *g_vm;
static jclass g_bridge_cls;
static jmethodID g_on_exit;
static jclass g_sound_cls;
static jmethodID g_snd_play, g_snd_stop, g_snd_volume;
static JNIEnv *g_game_env;        /* game thread, attached for its whole lifetime */

static pthread_t g_thread;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t g_wmx = PTHREAD_MUTEX_INITIALIZER;
static ANativeWindow *g_win;
static int g_running, g_paused, g_was_paused, g_quit;
static int g_mode_requested, g_mode_active = -1, g_fps = 20;
static char g_dir[512];

#define KQ 256
static struct { uint32_t avk; int down; } g_keys[KQ];
static int g_kh, g_kt;

/* ---------------- platform hooks ---------------- */

uint32_t plat_time_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u);
}

void plat_play_sound(int id, const char *name) { (void)id; (void)name; }

/* sound output: forwarded to SoundBridge (runs on its own audio thread) */
void plat_sound_play(int channel, const char *name, int volume)
{
    JNIEnv *env = g_game_env;
    if (!env || !g_sound_cls) return;
    jstring js = (*env)->NewStringUTF(env, name);
    (*env)->CallStaticVoidMethod(env, g_sound_cls, g_snd_play, (jint)channel, js, (jint)volume);
    (*env)->DeleteLocalRef(env, js);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}
void plat_sound_stop(int channel)
{
    JNIEnv *env = g_game_env;
    if (!env || !g_sound_cls) return;
    (*env)->CallStaticVoidMethod(env, g_sound_cls, g_snd_stop, (jint)channel);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}
void plat_sound_volume(int channel, int volume)
{
    JNIEnv *env = g_game_env;
    if (!env || !g_sound_cls) return;
    (*env)->CallStaticVoidMethod(env, g_sound_cls, g_snd_volume, (jint)channel, (jint)volume);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

/* Window buffer size follows the game screen: small screens (320x240) are doubled with nearest
 * neighbour for a sharper picture, larger ones (800x480, already doubled by the game) are copied 1:1.
 * Must be called with g_wmx held. */
static int g_geom_w, g_geom_h;
static void set_geometry_locked(int w, int h)
{
    int f = (w <= 400 && h <= 300) ? 2 : 1;
    ANativeWindow_setBuffersGeometry(g_win, w * f, h * f, WINDOW_FORMAT_RGB_565);
    g_geom_w = w; g_geom_h = h;
}

/* game picture (RGB565) -> window buffer */
void plat_present(const uint16_t *pix, int w, int h, int pitch)
{
    pthread_mutex_lock(&g_wmx);
    if (g_win) {
        if (w != g_geom_w || h != g_geom_h) set_geometry_locked(w, h);
        ANativeWindow_Buffer buf;
        if (ANativeWindow_lock(g_win, &buf, NULL) == 0) {
            if (buf.format == WINDOW_FORMAT_RGB_565 && buf.width >= w * 2 && buf.height >= h * 2) {
                for (int y = 0; y < h; y++) {
                    const uint16_t *src = (const uint16_t *)((const uint8_t *)pix + y * pitch);
                    uint16_t *d0 = (uint16_t *)buf.bits + (size_t)(y * 2) * buf.stride;
                    uint16_t *d1 = d0 + buf.stride;
                    for (int x = 0; x < w; x++) {
                        uint16_t c = src[x];
                        d0[x * 2] = c; d0[x * 2 + 1] = c;
                    }
                    memcpy(d1, d0, (size_t)w * 4);
                }
            } else if (buf.format == WINDOW_FORMAT_RGB_565) {
                int cw = w < buf.width ? w : buf.width, ch = h < buf.height ? h : buf.height;
                for (int y = 0; y < ch; y++)
                    memcpy((uint16_t *)buf.bits + (size_t)y * buf.stride, (const uint8_t *)pix + y * pitch, (size_t)cw * 2);
            }
            ANativeWindow_unlockAndPost(g_win);
        }
    }
    pthread_mutex_unlock(&g_wmx);
}

/* ---------------- game thread ---------------- */

static void notify_exit(int code)
{
    JNIEnv *env = g_game_env;
    if (!env) return;
    (*env)->CallStaticVoidMethod(env, g_bridge_cls, g_on_exit, (jint)code);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

static void *game_main(void *arg)
{
    (void)arg;
    if ((*g_vm)->AttachCurrentThread(g_vm, &g_game_env, NULL) != 0) g_game_env = NULL;
    int mode = g_mode_requested;
    if (rt_init(mode) != 0) {
        __android_log_print(ANDROID_LOG_WARN, TAG, "native mode not available, using interpreter");
        mode = RT_MODE_INTERP;
        rt_init(mode);
    }
    if (mode == RT_MODE_NATIVE) rt_fault_install();
    g_mode_active = mode;
    rt_verbose = 0;
    __android_log_print(ANDROID_LOG_INFO, TAG, "native part version %d, starting game in %s mode, data: %s",
                        BREW_VERSION_CODE, mode == RT_MODE_NATIVE ? "native" : "interpreter", g_dir);

    char mod[600];
    snprintf(mod, sizeof mod, "%s/bio3d.mod", g_dir);
    brew_files_init(g_dir);
    brew_set_frame_limit(g_fps);
    __android_log_print(ANDROID_LOG_INFO, TAG, "frame limit: %d fps", g_fps);
    if (brew_app_load(mod) != 0 || brew_app_start() != 0) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "failed to start the game");
        g_running = 0;
        notify_exit(1);
        if (g_game_env) (*g_vm)->DetachCurrentThread(g_vm);
        return NULL;
    }

    for (;;) {
        /* collect state changes and input */
        uint32_t kav[KQ]; int kdn[KQ]; int nk = 0;
        int pause_change = 0, quit;
        pthread_mutex_lock(&g_mx);
        while (g_kh != g_kt && nk < KQ) {
            kav[nk] = g_keys[g_kh].avk; kdn[nk] = g_keys[g_kh].down; nk++;
            g_kh = (g_kh + 1) % KQ;
        }
        if (g_paused != g_was_paused) { pause_change = g_paused ? 1 : -1; g_was_paused = g_paused; }
        quit = g_quit;
        pthread_mutex_unlock(&g_mx);
        if (quit) break;

        if (pause_change == 1) brew_app_suspend(1);
        if (pause_change == -1) brew_app_suspend(0);

        if (g_was_paused) {
            pthread_mutex_lock(&g_mx);
            while (g_paused && !g_quit) pthread_cond_wait(&g_cv, &g_mx);
            pthread_mutex_unlock(&g_mx);
            continue;
        }

        for (int i = 0; i < nk; i++) brew_key(kdn[i], kav[i]);
        int wait = brew_tick();
        if (brew_diag) {
            static uint32_t last_stat, f0, t0, e0;
            uint32_t now = plat_time_ms();
            if (now - last_stat >= 3000) {
                if (last_stat)
                    __android_log_print(ANDROID_LOG_INFO, TAG, "stats: %u frames/s, %u timer calls/s, %u events in 3 s",
                                        (brew_stat_frames - f0) / 3, (brew_stat_timers - t0) / 3, brew_stat_events - e0);
                last_stat = now; f0 = brew_stat_frames; t0 = brew_stat_timers; e0 = brew_stat_events;
            }
        }
        if (brew_exit_requested) break;
        if (wait > 0) {
            if (wait > 50) wait = 50;
            pthread_mutex_lock(&g_mx);
            if (g_kh == g_kt && !g_quit && g_paused == g_was_paused) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += (long)wait * 1000000L;
                if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
                pthread_cond_timedwait(&g_cv, &g_mx, &ts);
            }
            pthread_mutex_unlock(&g_mx);
        }
    }
    brew_app_stop();
    g_running = 0;
    notify_exit(0);
    if (g_game_env) (*g_vm)->DetachCurrentThread(g_vm);
    return NULL;
}

/* ---------------- JNI ---------------- */

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved)
{
    (void)reserved;
    g_vm = vm;
    return JNI_VERSION_1_6;
}

JNIEXPORT jboolean JNICALL
JNI_FN(start)(JNIEnv *env, jclass cls, jstring dir, jint mode, jint fps)
{
    if (g_running) return JNI_TRUE;
    if (!g_bridge_cls) {
        g_bridge_cls = (jclass)(*env)->NewGlobalRef(env, cls);
        g_on_exit = (*env)->GetStaticMethodID(env, cls, "onGameExit", "(I)V");
        jclass sc = (*env)->FindClass(env, JNI_PKG_PATH "/SoundBridge");
        if (sc) {
            g_sound_cls = (jclass)(*env)->NewGlobalRef(env, sc);
            g_snd_play = (*env)->GetStaticMethodID(env, sc, "play", "(ILjava/lang/String;I)V");
            g_snd_stop = (*env)->GetStaticMethodID(env, sc, "stop", "(I)V");
            g_snd_volume = (*env)->GetStaticMethodID(env, sc, "volume", "(II)V");
            if (!g_snd_play || !g_snd_stop || !g_snd_volume) g_sound_cls = NULL;
        }
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); g_sound_cls = NULL; }
    }
    const char *d = (*env)->GetStringUTFChars(env, dir, NULL);
    snprintf(g_dir, sizeof g_dir, "%s", d);
    (*env)->ReleaseStringUTFChars(env, dir, d);
    g_mode_requested = mode;
    g_fps = fps;
    g_running = 1;
    g_quit = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8u << 20);
    if (pthread_create(&g_thread, &attr, game_main, NULL) != 0) {
        g_running = 0;
        pthread_attr_destroy(&attr);
        return JNI_FALSE;
    }
    pthread_attr_destroy(&attr);
    pthread_detach(g_thread);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
JNI_FN(setSurface)(JNIEnv *env, jclass cls, jobject surface)
{
    (void)cls;
    pthread_mutex_lock(&g_wmx);
    if (g_win) { ANativeWindow_release(g_win); g_win = NULL; }
    if (surface) {
        g_win = ANativeWindow_fromSurface(env, surface);
        if (g_win) set_geometry_locked(SCREEN_W, SCREEN_H);
    }
    pthread_mutex_unlock(&g_wmx);
}

JNIEXPORT void JNICALL
JNI_FN(key)(JNIEnv *env, jclass cls, jint avk, jboolean down)
{
    (void)env; (void)cls;
    if (brew_diag) __android_log_print(ANDROID_LOG_INFO, TAG, "key %04x %s received", (unsigned)avk, down ? "down" : "up");
    pthread_mutex_lock(&g_mx);
    int next = (g_kt + 1) % KQ;
    if (next != g_kh) {
        g_keys[g_kt].avk = (uint32_t)avk;
        g_keys[g_kt].down = down ? 1 : 0;
        g_kt = next;
    }
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mx);
}

JNIEXPORT void JNICALL
JNI_FN(pause)(JNIEnv *env, jclass cls, jboolean p)
{
    (void)env; (void)cls;
    pthread_mutex_lock(&g_mx);
    g_paused = p ? 1 : 0;
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mx);
}

JNIEXPORT jint JNICALL
JNI_FN(nativeVersion)(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    return BREW_VERSION_CODE;
}

JNIEXPORT void JNICALL
JNI_FN(setTurnScale)(JNIEnv *env, jclass cls, jint permille)
{
    (void)env; (void)cls;
    brew_set_turn_scale((int)permille);
}

JNIEXPORT void JNICALL
JNI_FN(setDiagnostics)(JNIEnv *env, jclass cls, jboolean on)
{
    (void)env; (void)cls;
    brew_diag = on ? 1 : 0;
}

JNIEXPORT jint JNICALL
JNI_FN(activeMode)(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    return g_mode_active;
}

JNIEXPORT jboolean JNICALL
JNI_FN(isRunning)(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    return g_running ? JNI_TRUE : JNI_FALSE;
}
