/* mouselet.h - shared contract between main.c, config.c, daemon.c, actions.c, ui.m (DESIGN.md 9.2). */
#ifndef MOUSELET_H
#define MOUSELET_H
#include <stdint.h>

#define ML_BUNDLE_ID     "com.mouselet.Mouselet"
#define ML_AGENT_LABEL   "com.mouselet.daemon"
#define ML_MENUBAR_LABEL "com.mouselet.menubar"   /* section 12 */
#define ML_NOTE_RELOAD   "com.mouselet.reload"    /* UI -> daemon */
#define ML_NOTE_STATUS   "com.mouselet.status"    /* daemon -> UI */
#define ML_MAX_BUTTONS   8
#define ML_MAX_DEVICES   4
#define ML_ID_LEN        32   /* device id incl. NUL; chars [0-9a-z-] only (section 11) */

/* Action types; text forms in section 4.1. CLICK: arg = target CID. KEY: arg = vk, mods, label. */
enum {
    ML_ACT_DEFAULT, ML_ACT_NONE, ML_ACT_CLICK, ML_ACT_KEY, ML_ACT_MISSION_CONTROL, ML_ACT_APP_EXPOSE,
    ML_ACT_SHOW_DESKTOP, ML_ACT_DESKTOP_LEFT, ML_ACT_DESKTOP_RIGHT, ML_ACT_WHEEL_TOGGLE, ML_ACT_GESTURE,
    ML_ACT_HSCROLL   /* held: the wheel scrolls horizontally (buttons only) */
};

/* Modifier bits: same values as CGEventFlags / NSEventModifierFlags. */
#define ML_MOD_SHIFT 0x00020000u
#define ML_MOD_CTRL  0x00040000u
#define ML_MOD_ALT   0x00080000u
#define ML_MOD_CMD   0x00100000u
#define ML_MOD_FN    0x00800000u

/* type: ML_ACT_*. CLICK: arg = target CID. KEY: arg = virtual keycode, mods = ML_MOD_* bits, label =
   NUL-terminated UTF-8 display text. Unused fields are 0. */
typedef struct { uint8_t type; uint16_t arg; uint32_t mods; char label[12]; } ml_action;

enum { ML_WHEEL_KEEP = 0, ML_WHEEL_FREE, ML_WHEEL_RATCHET, ML_WHEEL_SMART };
enum { ML_G_TAP = 0, ML_G_UP, ML_G_DOWN, ML_G_LEFT, ML_G_RIGHT, ML_G_COUNT };

/* dpi: 0 = keep. ss_threshold: 1..50. wheel_torque: 0 = keep, 1..100. wheel_invert: -1 = keep, 0, 1.
   autostart, menubar: 0 or 1, UI only (menubar: global file only, section 12.3). */
typedef struct {
    int dpi, wheel_mode, ss_threshold, wheel_torque, wheel_invert, autostart, menubar;
    int nbuttons;       /* 0..ML_MAX_BUTTONS */
    struct { uint16_t cid; ml_action act; } buttons[ML_MAX_BUTTONS];
    ml_action gesture[ML_G_COUNT];
} ml_config;

typedef struct {
    int  pid, perm_input, perm_post, connected;
    char name[48];
    int  battery;       /* 0..100, -1 unknown */
    int  charging, dpi, dpi_min, dpi_max, dpi_step, dpi_default;
    int  ss_feature;    /* 0, 0x2110, 0x2111 */
    int  wheel_mode;    /* ML_WHEEL_FREE / RATCHET / SMART; ML_WHEEL_KEEP if n/a */
    int  ss_threshold, torque_cap, wheel_torque, invert_cap, wheel_invert, nbuttons;
    uint16_t buttons[ML_MAX_BUTTONS];
    int  ndevices;      /* global status file only: ids of the connected mice */
    char devices[ML_MAX_DEVICES][ML_ID_LEN];
} ml_status;

/* ---- config.c ----
   `id` selects the file (section 11): NULL = <dir>/config or <dir>/status, else <dir>/config-<id> or
   <dir>/status-<id>. An empty, too long or non-[0-9a-z-] id returns -1 without touching the disk.
   Loads return 0 if the file was read, else -1; saves write atomically (creating the directory) and
   return 0 or -1. ml_config_load always leaves *c valid: defaults for missing or invalid keys, numbers
   clamped. ml_status_load zero-fills *s first (battery -1). ml_status_save writes the device keys as
   0 / empty when !s->connected. */
void ml_config_defaults(ml_config *c);   /* section 4.1: as if the file were empty */
int  ml_config_load(const char *id, ml_config *c);
int  ml_config_save(const char *id, const ml_config *c);
int  ml_status_load(const char *id, ml_status *s);
int  ml_status_save(const char *id, const ml_status *s);
/* Action grammar of section 4.1. parse: 0, or -1 with *a = ML_ACT_DEFAULT. format: text length, or
   -1 if cap is too small (48 always suffices). */
int  ml_action_parse(const char *text, ml_action *a);
int  ml_action_format(const ml_action *a, char *buf, int cap);
/* 1 if any KEY / DESKTOP_LEFT / DESKTOP_RIGHT / HSCROLL is bound to a button, or to a gesture while some
   button is GESTURE. */
int  ml_config_needs_post(const ml_config *c);
const char *ml_dir(void);   /* data directory, no trailing slash, static storage; creates nothing */
void ml_notify(const char *name);   /* notify_post(name) */

int daemon_main(int verbose);   /* daemon.c; returns the exit code */
int ui_main(void);              /* ui.m */
int menubar_main(void);         /* ui.m, `--menubar` (section 12) */

#endif
