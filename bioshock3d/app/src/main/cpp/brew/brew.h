/*
 * BREW definitions used by the runtime (values reconstructed from the game binary).
 */
#ifndef BREW_BREW_H
#define BREW_BREW_H

#include "rt.h"

/* error codes */
#define SUCCESS          0
#define EFAILED          1
#define ENOMEMORY        2
#define ECLASSNOTSUPPORT 3
#define EBADPARM         14
#define EUNSUPPORTED     20

/* events */
#define EVT_APP_START    0x0000
#define EVT_APP_STOP     0x0001
#define EVT_APP_SUSPEND  0x0002
#define EVT_APP_RESUME   0x0003
#define EVT_KEY          0x0100
#define EVT_KEY_PRESS    0x0101
#define EVT_KEY_RELEASE  0x0102
#define KB_AUTOREPEAT    0x00010000   /* dwParam flag of repeated EVT_KEY */

/* key codes (AVK_*) */
#define AVK_0       0xE021
#define AVK_1       0xE022
#define AVK_2       0xE023
#define AVK_3       0xE024
#define AVK_4       0xE025
#define AVK_5       0xE026
#define AVK_6       0xE027
#define AVK_7       0xE028
#define AVK_8       0xE029
#define AVK_9       0xE02A
#define AVK_STAR    0xE02B
#define AVK_POUND   0xE02C
#define AVK_POWER   0xE02D
#define AVK_END     0xE02E
#define AVK_SEND    0xE02F
#define AVK_CLR     0xE030
#define AVK_UP      0xE031
#define AVK_DOWN    0xE032
#define AVK_LEFT    0xE033
#define AVK_RIGHT   0xE034
#define AVK_SELECT  0xE035
#define AVK_SOFT1   0xE036
#define AVK_SOFT2   0xE037

/* screen of the target handset (default LG enV 320x240, can be changed before loading) */
extern int brew_screen_w, brew_screen_h;
void brew_set_screen(int w, int h);
#define SCREEN_W brew_screen_w
#define SCREEN_H brew_screen_h

/* runtime internals */
uint32_t brew_build_helpers(void);
uint32_t brew_app_instance(void);
uint32_t brew_shell(void);
void     brew_shell_init(void);
uint32_t brew_create_instance(uint32_t clsid);

/* timers & callbacks */
void     brew_set_timer(uint32_t ms, uint32_t pfn, uint32_t user);
void     brew_cancel_timer(uint32_t pfn, uint32_t user);
int      brew_timer_pending(uint32_t pfn, uint32_t user);
void     brew_resume_cb(uint32_t pcb);
void     brew_post_event(uint32_t evt, uint32_t wp, uint32_t dw);
uint32_t brew_send_event(uint32_t evt, uint32_t wp, uint32_t dw);

void     brew_defer(uint32_t pfn, uint32_t user);   /* call pfn(user) on next tick */

/* display */
uint32_t brew_display_dest(void);     /* current destination IDIB */
void     brew_display_init(void);
uint32_t brew_new_display(void);
void     brew_present(void);

/* files */
void     brew_files_init(const char *root);
uint32_t brew_new_filemgr(void);

/* misc interfaces */
uint32_t brew_new_memstream(void);
uint32_t brew_new_image(uint32_t clsid);
uint32_t brew_new_soundplayer(uint32_t clsid);
uint32_t brew_new_heap(void);
uint32_t brew_new_generic(uint32_t clsid);

/* app control */
int      brew_app_load(const char *modpath);
int      brew_app_start(void);
int      brew_tick(void);            /* returns ms until next timer (or 1000) */
void     brew_key(int down, uint32_t avk);
void     brew_app_stop(void);
void     brew_app_suspend(int suspend);
void     brew_set_frame_limit(int fps);   /* 0 = unlimited */
void     brew_set_key_repeat(int delay_ms, int rate_ms);  /* rate 0 = off */
void     brew_set_turn_scale(int permille);               /* turn speed, 1000 = game default */
extern int brew_diag;
extern uint32_t brew_stat_events, brew_stat_timers, brew_stat_frames;
extern int brew_exit_requested;

#endif
