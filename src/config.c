/* config.c - config and status files, action text, data directory, notifications.
   DESIGN.md sections 4, 4.1, 4.2, 9.2, 9.4, 11. libc + <notify.h> only. */
#include "mouselet.h"
#include <fcntl.h>
#include <limits.h>
#include <notify.h>
#include <pwd.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Fixed-size string tables (no pointers, so no rebase fixups). act_names[ML_ACT_*], then the five
   CLICK forms in click_cids order. */
static const char act_names[17][18] = { "default", "none", "", "", "mission_control", "app_expose",
    "show_desktop", "desktop_left", "desktop_right", "wheel_toggle", "gesture", "horizontal_scroll",
    "click:left", "click:right", "click:middle", "click:back", "click:forward" };
static const uint16_t click_cids[5] = { 0x0050, 0x0051, 0x0052, 0x0053, 0x0056 };
static const char mod_names[5][6] = { "cmd", "shift", "alt", "ctrl", "fn" };
static const uint32_t mod_bits[5] = { ML_MOD_CMD, ML_MOD_SHIFT, ML_MOD_ALT, ML_MOD_CTRL, ML_MOD_FN };
static const char wheel_names[4][8] = { "keep", "free", "ratchet", "smart" };
static const char gesture_keys[ML_G_COUNT][6] = { "tap", "up", "down", "left", "right" };

/* Index of the non-empty entry equal to s[0..len), or -1. */
static int lookup(const char *s, size_t len, const char *tab, int stride, int n)
{
    for (int i = 0; i < n; i++, tab += stride)
        if (len && !strncmp(tab, s, len) && !tab[len]) return i;
    return -1;
}
#define LOOKUP(s, tab) lookup(s, strlen(s), (tab)[0], sizeof (tab)[0], sizeof (tab) / sizeof (tab)[0])

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Optional '-', then 1+ decimal digits, nothing else; accumulation stops at 9 digits. Clamped. */
static int num(const char *s, int lo, int hi, int *out)
{
    int neg = *s == '-';
    long v = 0;
    if (!s[neg] || s[neg + strspn(s + neg, "0123456789")]) return -1;
    for (s += neg; *s; s++)
        if (v < 100000000) v = v * 10 + (*s - '0');
    *out = clampi((int)(neg ? -v : v), lo, hi);
    return 0;
}

/* Value of s if it is 1..8 hex digits (exactly n of them unless n is 0), else -1. */
static long hexn(const char *s, size_t n)
{
    size_t l = strlen(s);
    if (l < 1 || l > 8 || (n && l != n) || strspn(s, "0123456789abcdefABCDEF") != l) return -1;
    return strtol(s, NULL, 16);
}

/* Device id of section 11: 1..ML_ID_LEN-1 chars of [0-9a-z-]. Returns its length, or 0. */
static size_t id_ok(const char *s)
{
    size_t n = strspn(s, "-0123456789abcdefghijklmnopqrstuvwxyz");
    return s[n] || n >= ML_ID_LEN ? 0 : n;
}

/* Bytes a KEY label may not contain (besides NUL). */
#define BAD "\1\2\3\4\5\6\7\10\11\12\13\14\15\16\17\20\21\22\23\24\25\26\27\30\31\32\33\34\35\36\37:\177"

const char *ml_dir(void)
{
    static char dir[PATH_MAX];
    if (!dir[0]) {
        const char *h = getenv("HOME");
        struct passwd *pw;
        if (!h || !*h) h = (pw = getpwuid(getuid())) ? pw->pw_dir : "/tmp";
        snprintf(dir, sizeof dir, "%s/Library/Application Support/Mouselet", h);
    }
    return dir;
}

void ml_notify(const char *name) { notify_post(name); }

/* <dir>/<base> (id NULL) or <dir>/<base>-<id>. -1 for an invalid id: nothing may touch the disk. */
static int file_path(char *path, const char *base, const char *id)
{
    if (id && !id_ok(id)) return -1;
    snprintf(path, PATH_MAX, id ? "%s/%s-%s" : "%s/%s", ml_dir(), base, id);
    return 0;
}

/* Call fn for each "key=value" line of at most 127 bytes (a final '\r' is dropped, '#' comments). */
static int read_kv(const char *base, const char *id, void (*fn)(char *, char *, void *), void *ctx)
{
    char path[PATH_MAX], *line = NULL, *v;
    size_t cap = 0;
    ssize_t n;
    FILE *f;
    int fd;
    if (file_path(path, base, id) || (fd = open(path, O_RDONLY | O_CLOEXEC)) < 0) return -1;
    if (!(f = fdopen(fd, "r"))) {
        close(fd);
        return -1;
    }
    while ((n = getline(&line, &cap, f)) > 0) {
        n -= line[n - 1] == '\n';
        if (!n || n > 127) continue;
        line[n - (line[n - 1] == '\r')] = 0;
        v = line;
        strsep(&v, "=");   /* splits off the key */
        if (v) fn(line, v, ctx);   /* '#' comments end up as unknown keys */
    }
    free(line);
    fclose(f);
    return 0;
}

/* mkdir -p the data directory (each component 0700), write <path>.tmp, rename it over <path>. */
static int write_atomic(const char *base, const char *id, const char *data, int len)
{
    char path[PATH_MAX], tmp[PATH_MAX];
    int fd, ok;
    if (file_path(path, base, id)) return -1;
    strcpy(tmp, ml_dir());
    for (char *p = tmp; (p = strchr(p + 1, '/')); *p = '/') {
        *p = 0;
        mkdir(tmp, 0700);
    }
    mkdir(tmp, 0700);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if ((fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600)) < 0) return -1;
    ok = write(fd, data, len) == len;
    if (close(fd) || !ok || rename(tmp, path)) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* Append to the local buffer b; every file written here is far below sizeof b. */
#define PUT(...) (n += snprintf(b + n, sizeof b - n, __VA_ARGS__))

int ml_action_parse(const char *t, ml_action *a)
{
    const char *s, *e, *p;
    uint32_t mods = 0;
    int i, vk = 0, nd;
    size_t ll;
    memset(a, 0, sizeof *a);
    if ((i = LOOKUP(t, act_names)) >= 0) {
        a->type = i > ML_ACT_HSCROLL ? ML_ACT_CLICK : (uint8_t)i;
        a->arg = i > ML_ACT_HSCROLL ? click_cids[i - ML_ACT_HSCROLL - 1] : 0;
        return 0;
    }
    if (strncmp(t, "key:", 4)) return -1;
    s = t + 4;
    if (!(e = strchr(s, ':')) || e == s) return -1;
    if (strncmp(s, "-:", 2))                    /* "-" = no modifiers, else names joined by '+' */
        for (;; s = p + 1) {
            p = s + strcspn(s, "+:");
            if ((i = lookup(s, p - s, mod_names[0], sizeof mod_names[0], 5)) < 0) return -1;
            mods |= mod_bits[i];
            if (p == e) break;
        }
    for (s = e + 1, nd = 0; nd < 4 && s[nd] >= '0' && s[nd] <= '9'; nd++) vk = vk * 10 + (s[nd] - '0');
    if (nd < 1 || nd > 3 || s[nd] != ':' || vk > 127) return -1;
    s += nd + 1;
    if ((ll = strlen(s)) < 1 || ll > 11 || s[strcspn(s, BAD)]) return -1;
    a->type = ML_ACT_KEY;
    a->arg = (uint16_t)vk;
    a->mods = mods;
    memcpy(a->label, s, ll + 1);
    return 0;
}

int ml_action_format(const ml_action *a, char *buf, int cap)
{
    char tmp[48], m[24] = "", *o = m;
    const char *s = a->type <= ML_ACT_HSCROLL && act_names[a->type][0] ? act_names[a->type] : "default";
    int n;
    if (a->type == ML_ACT_CLICK) {
        for (int i = 0; i < 5; i++)
            if (click_cids[i] == a->arg) s = act_names[ML_ACT_HSCROLL + 1 + i];
    } else if (a->type == ML_ACT_KEY && a->arg <= 127) {
        for (int i = 0; i < 5; i++)
            if (a->mods & mod_bits[i]) o = stpcpy(stpcpy(o, o > m ? "+" : ""), mod_names[i]);
        o = tmp + snprintf(tmp, sizeof tmp, "key:%s:%u:", *m ? m : "-", (unsigned)a->arg);
        snprintf(o, 12, "%.11s", *a->label ? a->label : "?");
        while (*(o += strcspn(o, BAD))) *o = ';';   /* the label must stay parseable */
        s = tmp;
    }
    if ((n = (int)strlen(s)) >= cap) return -1;
    memcpy(buf, s, (size_t)n + 1);
    return n;
}

void ml_config_defaults(ml_config *c)
{
    memset(c, 0, sizeof *c);
    c->ss_threshold = 12;
    c->wheel_invert = -1;
    c->autostart = c->menubar = 1;
    for (int i = 0; i < ML_G_COUNT; i++) c->gesture[i].type = ML_ACT_NONE;
}

#define GESTURE_OK(a) ((a).type != ML_ACT_DEFAULT && (a).type != ML_ACT_CLICK && \
                       (a).type != ML_ACT_GESTURE && (a).type != ML_ACT_HSCROLL)
#define NEEDS_POST(a) ((a).type == ML_ACT_KEY || (a).type == ML_ACT_DESKTOP_LEFT || \
                       (a).type == ML_ACT_DESKTOP_RIGHT || (a).type == ML_ACT_HSCROLL)

/* The scalar keys of section 4.1 plus `menubar` (section 12.3), in file order; they are the first
   CFG_N ints of ml_config. Index CFG_WHEEL takes a wheel name instead of a number. */
static const struct { char key[13]; int lo, hi; } cfg_keys[] = {
    { "dpi", 0, 65535 }, { "wheel_mode", ML_WHEEL_KEEP, ML_WHEEL_SMART }, { "ss_threshold", 1, 50 },
    { "wheel_torque", 0, 100 }, { "wheel_invert", -1, 1 }, { "autostart", 0, 1 }, { "menubar", 0, 1 } };
enum { CFG_N = sizeof cfg_keys / sizeof cfg_keys[0], CFG_WHEEL = 1 };
typedef char cfg_layout_check[offsetof(ml_config, nbuttons) == CFG_N * sizeof(int) ? 1 : -1];

static void config_kv(char *k, char *v, void *ctx)
{
    ml_config *c = ctx;
    ml_action a;
    long cid;
    int n;
    for (int i = 0; i < CFG_N; i++)
        if (!strcmp(k, cfg_keys[i].key)) {
            if (i == CFG_WHEEL ? (n = LOOKUP(v, wheel_names)) >= 0
                               : !num(v, cfg_keys[i].lo, cfg_keys[i].hi, &n))
                ((int *)c)[i] = n;
            return;
        }
    if (!strncmp(k, "button.", 7) && (cid = hexn(k + 7, 4)) >= 0 && !ml_action_parse(v, &a)) {
        for (n = 0; n < c->nbuttons && c->buttons[n].cid != cid; n++)
            ;
        if (n == ML_MAX_BUTTONS) return;
        c->nbuttons += n == c->nbuttons;
        c->buttons[n].cid = (uint16_t)cid;
        c->buttons[n].act = a;
    } else if (!strncmp(k, "gesture.", 8) && (n = LOOKUP(k + 8, gesture_keys)) >= 0 && !ml_action_parse(v, &a)
               && GESTURE_OK(a)) {
        c->gesture[n] = a;
    }
}

int ml_config_load(const char *id, ml_config *c)
{
    ml_config_defaults(c);
    return read_kv("config", id, config_kv, c);
}

int ml_config_save(const char *id, const ml_config *c)
{
    char b[2048], txt[48];
    int n = 0;
    for (int i = 0; i < CFG_N; i++) {
        int v = clampi(((const int *)c)[i], cfg_keys[i].lo, cfg_keys[i].hi);
        if (i == CFG_WHEEL) PUT("%s=%s\n", cfg_keys[i].key, wheel_names[v]);
        else PUT("%s=%d\n", cfg_keys[i].key, v);
    }
    for (int i = 0; i < clampi(c->nbuttons, 0, ML_MAX_BUTTONS); i++) {
        ml_action_format(&c->buttons[i].act, txt, sizeof txt);
        PUT("button.%04x=%s\n", c->buttons[i].cid, txt);
    }
    for (int i = 0; i < ML_G_COUNT; i++)
        PUT("gesture.%s=%s\n", gesture_keys[i], GESTURE_OK(c->gesture[i])
            && ml_action_format(&c->gesture[i], txt, sizeof txt) > 0 ? txt : "none");
    return write_atomic("config", id, b, n);
}

int ml_config_needs_post(const ml_config *c)
{
    int g = 0, p = 0;
    for (int i = 0; i < clampi(c->nbuttons, 0, ML_MAX_BUTTONS); i++) {
        p |= NEEDS_POST(c->buttons[i].act);
        g |= c->buttons[i].act.type == ML_ACT_GESTURE;
    }
    for (int i = 0; g && i < ML_G_COUNT; i++) p |= NEEDS_POST(c->gesture[i]);
    return p;
}

enum { T_INT, T_NAME, T_HEX, T_WHEEL, T_BUTTONS, T_DEVICES };
#define SK(k, t) { #k, t, (uint8_t)offsetof(ml_status, k) }
static const struct { char key[13]; uint8_t type, off; } st_keys[] = {
    SK(pid, T_INT), SK(perm_input, T_INT), SK(perm_post, T_INT), SK(devices, T_DEVICES), SK(connected, T_INT),
    /* device keys from here on (index >= ST_DEVICE) */
    SK(name, T_NAME), SK(battery, T_INT), SK(charging, T_INT), SK(dpi, T_INT), SK(dpi_min, T_INT),
    SK(dpi_max, T_INT), SK(dpi_step, T_INT), SK(dpi_default, T_INT), SK(ss_feature, T_HEX),
    SK(wheel_mode, T_WHEEL), SK(ss_threshold, T_INT), SK(torque_cap, T_INT), SK(wheel_torque, T_INT),
    SK(invert_cap, T_INT), SK(wheel_invert, T_INT), SK(buttons, T_BUTTONS) };
enum { ST_N = sizeof st_keys / sizeof st_keys[0], ST_DEVICE = 5 };
typedef char st_off_check[offsetof(ml_status, devices) < 256 ? 1 : -1];

static void status_kv(char *k, char *v, void *ctx)
{
    ml_status *s = ctx;
    int i, n;
    long x;
    for (i = 0; i < ST_N && strcmp(k, st_keys[i].key); i++)
        ;
    if (i == ST_N) return;
    char *f = (char *)s + st_keys[i].off, *e;
    int t = st_keys[i].type;
    if (t == T_INT && !num(v, -1000000000, 1000000000, &n)) *(int *)f = n;
    if (t == T_HEX && (x = hexn(v, 0)) >= 0) *(int *)f = (int)x;
    if (t == T_WHEEL) *(int *)f = (n = LOOKUP(v, wheel_names)) > 0 ? n : ML_WHEEL_KEEP;
    if (t == T_NAME) snprintf(f, sizeof s->name, "%s", v);
    if (t == T_BUTTONS)             /* stops at the first bad entry */
        for (s->nbuttons = 0; (e = strsep(&v, ",")) && s->nbuttons < ML_MAX_BUTTONS && (x = hexn(e, 4)) >= 0;)
            s->buttons[s->nbuttons++] = (uint16_t)x;
    if (t == T_DEVICES)             /* skips bad ids */
        for (s->ndevices = 0; (e = strsep(&v, ",")) && s->ndevices < ML_MAX_DEVICES;)
            if ((n = (int)id_ok(e))) memcpy(s->devices[s->ndevices++], e, (size_t)n + 1);
}

int ml_status_load(const char *id, ml_status *s)
{
    memset(s, 0, sizeof *s);
    s->battery = -1;
    return read_kv("status", id, status_kv, s);
}

int ml_status_save(const char *id, const ml_status *s)
{
    char b[2048];
    int n = 0;
    PUT("version=1\n");
    for (int i = 0; i < ST_N; i++) {
        const char *f = (const char *)s + st_keys[i].off;
        int t = st_keys[i].type, on = s->connected || i < ST_DEVICE, v = on ? *(const int *)f : 0;
        PUT("%s=", st_keys[i].key);
        if (t == T_INT || t == T_HEX) PUT(t == T_INT ? "%d" : "%x", v);
        if (t == T_NAME && on) PUT("%.47s", f);
        if (t == T_WHEEL && v > ML_WHEEL_KEEP && v <= ML_WHEEL_SMART) PUT("%s", wheel_names[v]);
        for (int j = 0; t == T_BUTTONS && on && j < clampi(s->nbuttons, 0, ML_MAX_BUTTONS); j++)
            PUT(&",%04x"[!j], s->buttons[j]);
        for (int j = 0; t == T_DEVICES && !id && j < clampi(s->ndevices, 0, ML_MAX_DEVICES); j++)
            PUT(&",%.31s"[!j], s->devices[j]);   /* devices stay empty in status-<id> (section 11.2) */
        PUT("\n");
    }
    return write_atomic("status", id, b, n);
}
