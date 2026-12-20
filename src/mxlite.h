/* mxlite.h - shared contract between main.c, config.c, daemon.c, actions.c, ui.m.
   Defined by DESIGN.md section 9.2. Do not edit. */
#ifndef MXLITE_H
#define MXLITE_H

#include <stdint.h>

#define MX_BUNDLE_ID    "com.mxlite.MXLite"
#define MX_AGENT_LABEL  "com.mxlite.daemon"
#define MX_MENUBAR_LABEL "com.mxlite.menubar"   /* DESIGN.md section 12 */
#define MX_NOTE_RELOAD  "com.mxlite.reload"   /* UI -> daemon */
#define MX_NOTE_STATUS  "com.mxlite.status"   /* daemon -> UI */
#define MX_MAX_BUTTONS  8
#define MX_MAX_DEVICES  4
#define MX_ID_LEN       32   /* device id incl. NUL; chars [0-9a-z-] only. DESIGN.md section 11 */

/* Action types. Text forms are listed in DESIGN.md section 4.1. */
enum {
    MX_ACT_DEFAULT = 0,     /* "default" */
    MX_ACT_NONE,            /* "none" */
    MX_ACT_CLICK,           /* "click:<name>", arg = target CID */
    MX_ACT_KEY,             /* "key:<mods>:<vk>:<label>", arg = vk, mods, label */
    MX_ACT_MISSION_CONTROL, /* "mission_control" */
    MX_ACT_APP_EXPOSE,      /* "app_expose" */
    MX_ACT_SHOW_DESKTOP,    /* "show_desktop" */
    MX_ACT_DESKTOP_LEFT,    /* "desktop_left" */
    MX_ACT_DESKTOP_RIGHT,   /* "desktop_right" */
    MX_ACT_WHEEL_TOGGLE,    /* "wheel_toggle" */
    MX_ACT_GESTURE          /* "gesture" */
};

/* Modifier bits: same values as CGEventFlags / NSEventModifierFlags. */
#define MX_MOD_SHIFT 0x00020000u
#define MX_MOD_CTRL  0x00040000u
#define MX_MOD_ALT   0x00080000u
#define MX_MOD_CMD   0x00100000u
#define MX_MOD_FN    0x00800000u

typedef struct {
    uint8_t  type;       /* MX_ACT_* */
    uint16_t arg;        /* CLICK: target CID. KEY: virtual keycode. else 0 */
    uint32_t mods;       /* KEY: MX_MOD_* bits. else 0 */
    char     label[12];  /* KEY: NUL-terminated UTF-8 display text. else "" */
} mx_action;

enum { MX_WHEEL_KEEP = 0, MX_WHEEL_FREE, MX_WHEEL_RATCHET, MX_WHEEL_SMART };
enum { MX_G_TAP = 0, MX_G_UP, MX_G_DOWN, MX_G_LEFT, MX_G_RIGHT, MX_G_COUNT };

typedef struct {
    int dpi;            /* 0 = keep */
    int wheel_mode;     /* MX_WHEEL_* */
    int ss_threshold;   /* 1..50 */
    int wheel_torque;   /* 0 = keep, 1..100 */
    int wheel_invert;   /* -1 = keep, 0, 1 */
    int autostart;      /* 0 or 1; UI only */
    int menubar;        /* 0 or 1; UI only, global file (section 12.3) */
    int nbuttons;       /* 0..MX_MAX_BUTTONS */
    struct { uint16_t cid; mx_action act; } buttons[MX_MAX_BUTTONS];
    mx_action gesture[MX_G_COUNT];
} mx_config;

typedef struct {
    int  pid;
    int  perm_input, perm_post;
    int  connected;
    char name[48];
    int  battery;       /* 0..100, -1 unknown */
    int  charging;
    int  dpi, dpi_min, dpi_max, dpi_step, dpi_default;
    int  ss_feature;    /* 0, 0x2110, 0x2111 */
    int  wheel_mode;    /* MX_WHEEL_FREE / RATCHET / SMART; MX_WHEEL_KEEP if n/a */
    int  ss_threshold;
    int  torque_cap, wheel_torque;
    int  invert_cap, wheel_invert;
    int  nbuttons;
    uint16_t buttons[MX_MAX_BUTTONS];
    int  ndevices;      /* global status file only: ids of the connected mice */
    char devices[MX_MAX_DEVICES][MX_ID_LEN];
} mx_status;

/* ---- config.c (WP-C) ---- */

/* Fill with the "absent" defaults of section 4.1: dpi 0, MX_WHEEL_KEEP, ss_threshold 12,
   wheel_torque 0, wheel_invert -1, autostart 1, menubar 1, nbuttons 0, gestures MX_ACT_NONE. */
void mx_config_defaults(mx_config *c);

/* id selects the file (section 11): NULL = the global file <dir>/config or <dir>/status;
   otherwise <dir>/config-<id> or <dir>/status-<id>. An id that is empty, too long or contains a
   character outside [0-9a-z-] makes the call return -1 without touching the file system. */

/* Read the config file. Always leaves *c fully valid (defaults for anything missing or invalid;
   numeric values clamped to the documented ranges). Returns 0 if the file was read, -1 if it
   does not exist or cannot be opened. */
int  mx_config_load(const char *id, mx_config *c);

/* Write the config file atomically, every key of section 4.1 in table order, creating the directory
   if needed. Returns 0 or -1. */
int  mx_config_save(const char *id, const mx_config *c);

/* Read the status file. Zero-fills *s first (battery = -1). Returns 0 if read, -1 otherwise. */
int  mx_status_load(const char *id, mx_status *s);

/* Write the status file atomically in the key order of section 4.2 (plus `devices`, section 11). When s->connected == 0 the device
   keys are written as 0 / empty regardless of the struct contents. Returns 0 or -1. */
int  mx_status_save(const char *id, const mx_status *s);

/* Parse / format the action grammar of section 4.1.
   mx_action_parse returns 0 on success, -1 on error (then *a is MX_ACT_DEFAULT).
   mx_action_format writes a NUL-terminated string and returns its length, or -1 if cap is too
   small (48 bytes always suffices). */
int  mx_action_parse(const char *text, mx_action *a);
int  mx_action_format(const mx_action *a, char *buf, int cap);

/* 1 if posting synthetic key events is needed for this config (any KEY, DESKTOP_LEFT or
   DESKTOP_RIGHT among the buttons, or among the gestures when some button is GESTURE). */
int  mx_config_needs_post(const mx_config *c);

/* Absolute path of the data directory, no trailing slash. Static storage. Creates nothing. */
const char *mx_dir(void);

/* notify_post(name). */
void mx_notify(const char *name);

/* ---- entry points ---- */
int daemon_main(int verbose);   /* WP-A, daemon.c. Returns the process exit code. */
int ui_main(void);              /* WP-B, ui.m.     Returns the process exit code. */
int menubar_main(void);         /* ui.m, `--menubar` (section 12). Returns the process exit code. */

#endif
