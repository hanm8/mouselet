/* mouselet.h - shared contract between main.c, config.c, daemon.c, actions.c, ui.m.
   Defined by DESIGN.md section 9.2. Do not edit. */
#ifndef MOUSELET_H
#define MOUSELET_H

#include <stdint.h>

#define ML_BUNDLE_ID    "com.mouselet.Mouselet"
#define ML_AGENT_LABEL  "com.mouselet.daemon"
#define ML_MENUBAR_LABEL "com.mouselet.menubar"   /* DESIGN.md section 12 */
#define ML_NOTE_RELOAD  "com.mouselet.reload"   /* UI -> daemon */
#define ML_NOTE_STATUS  "com.mouselet.status"   /* daemon -> UI */
#define ML_MAX_BUTTONS  8
#define ML_MAX_DEVICES  4
#define ML_ID_LEN       32   /* device id incl. NUL; chars [0-9a-z-] only. DESIGN.md section 11 */

/* Action types. Text forms are listed in DESIGN.md section 4.1. */
enum {
    ML_ACT_DEFAULT = 0,     /* "default" */
    ML_ACT_NONE,            /* "none" */
    ML_ACT_CLICK,           /* "click:<name>", arg = target CID */
    ML_ACT_KEY,             /* "key:<mods>:<vk>:<label>", arg = vk, mods, label */
    ML_ACT_MISSION_CONTROL, /* "mission_control" */
    ML_ACT_APP_EXPOSE,      /* "app_expose" */
    ML_ACT_SHOW_DESKTOP,    /* "show_desktop" */
    ML_ACT_DESKTOP_LEFT,    /* "desktop_left" */
    ML_ACT_DESKTOP_RIGHT,   /* "desktop_right" */
    ML_ACT_WHEEL_TOGGLE,    /* "wheel_toggle" */
    ML_ACT_GESTURE          /* "gesture" */
};

/* Modifier bits: same values as CGEventFlags / NSEventModifierFlags. */
#define ML_MOD_SHIFT 0x00020000u
#define ML_MOD_CTRL  0x00040000u
#define ML_MOD_ALT   0x00080000u
#define ML_MOD_CMD   0x00100000u
#define ML_MOD_FN    0x00800000u

typedef struct {
    uint8_t  type;       /* ML_ACT_* */
    uint16_t arg;        /* CLICK: target CID. KEY: virtual keycode. else 0 */
    uint32_t mods;       /* KEY: ML_MOD_* bits. else 0 */
    char     label[12];  /* KEY: NUL-terminated UTF-8 display text. else "" */
} ml_action;

enum { ML_WHEEL_KEEP = 0, ML_WHEEL_FREE, ML_WHEEL_RATCHET, ML_WHEEL_SMART };
enum { ML_G_TAP = 0, ML_G_UP, ML_G_DOWN, ML_G_LEFT, ML_G_RIGHT, ML_G_COUNT };

typedef struct {
    int dpi;            /* 0 = keep */
    int wheel_mode;     /* ML_WHEEL_* */
    int ss_threshold;   /* 1..50 */
    int wheel_torque;   /* 0 = keep, 1..100 */
    int wheel_invert;   /* -1 = keep, 0, 1 */
    int autostart;      /* 0 or 1; UI only */
    int menubar;        /* 0 or 1; UI only, global file (section 12.3) */
    int nbuttons;       /* 0..ML_MAX_BUTTONS */
    struct { uint16_t cid; ml_action act; } buttons[ML_MAX_BUTTONS];
    ml_action gesture[ML_G_COUNT];
} ml_config;

typedef struct {
    int  pid;
    int  perm_input, perm_post;
    int  connected;
    char name[48];
    int  battery;       /* 0..100, -1 unknown */
    int  charging;
    int  dpi, dpi_min, dpi_max, dpi_step, dpi_default;
    int  ss_feature;    /* 0, 0x2110, 0x2111 */
    int  wheel_mode;    /* ML_WHEEL_FREE / RATCHET / SMART; ML_WHEEL_KEEP if n/a */
    int  ss_threshold;
    int  torque_cap, wheel_torque;
    int  invert_cap, wheel_invert;
    int  nbuttons;
    uint16_t buttons[ML_MAX_BUTTONS];
    int  ndevices;      /* global status file only: ids of the connected mice */
    char devices[ML_MAX_DEVICES][ML_ID_LEN];
} ml_status;

/* ---- config.c (WP-C) ---- */

/* Fill with the "absent" defaults of section 4.1: dpi 0, ML_WHEEL_KEEP, ss_threshold 12,
   wheel_torque 0, wheel_invert -1, autostart 1, menubar 1, nbuttons 0, gestures ML_ACT_NONE. */
void ml_config_defaults(ml_config *c);

/* id selects the file (section 11): NULL = the global file <dir>/config or <dir>/status;
   otherwise <dir>/config-<id> or <dir>/status-<id>. An id that is empty, too long or contains a
   character outside [0-9a-z-] makes the call return -1 without touching the file system. */

/* Read the config file. Always leaves *c fully valid (defaults for anything missing or invalid;
   numeric values clamped to the documented ranges). Returns 0 if the file was read, -1 if it
   does not exist or cannot be opened. */
int  ml_config_load(const char *id, ml_config *c);

/* Write the config file atomically, every key of section 4.1 in table order, creating the directory
   if needed. Returns 0 or -1. */
int  ml_config_save(const char *id, const ml_config *c);

/* Read the status file. Zero-fills *s first (battery = -1). Returns 0 if read, -1 otherwise. */
int  ml_status_load(const char *id, ml_status *s);

/* Write the status file atomically in the key order of section 4.2 (plus `devices`, section 11). When s->connected == 0 the device
   keys are written as 0 / empty regardless of the struct contents. Returns 0 or -1. */
int  ml_status_save(const char *id, const ml_status *s);

/* Parse / format the action grammar of section 4.1.
   ml_action_parse returns 0 on success, -1 on error (then *a is ML_ACT_DEFAULT).
   ml_action_format writes a NUL-terminated string and returns its length, or -1 if cap is too
   small (48 bytes always suffices). */
int  ml_action_parse(const char *text, ml_action *a);
int  ml_action_format(const ml_action *a, char *buf, int cap);

/* 1 if posting synthetic key events is needed for this config (any KEY, DESKTOP_LEFT or
   DESKTOP_RIGHT among the buttons, or among the gestures when some button is GESTURE). */
int  ml_config_needs_post(const ml_config *c);

/* Absolute path of the data directory, no trailing slash. Static storage. Creates nothing. */
const char *ml_dir(void);

/* notify_post(name). */
void ml_notify(const char *name);

/* ---- entry points ---- */
int daemon_main(int verbose);   /* WP-A, daemon.c. Returns the process exit code. */
int ui_main(void);              /* WP-B, ui.m.     Returns the process exit code. */
int menubar_main(void);         /* ui.m, `--menubar` (section 12). Returns the process exit code. */

#endif
