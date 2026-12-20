/* config.c - config and status files, action text, data directory, notifications.
   DESIGN.md sections 4, 4.1, 4.2, 9.2, 9.4, 11. libc + <notify.h> only. */
#include "mouselet.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <notify.h>
#include <pwd.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Fixed-size string tables: no pointers, so no rebase fixups. */
static const char act_names[11][16] = {
    "default", "none", "", "", "mission_control", "app_expose", "show_desktop",
    "desktop_left", "desktop_right", "wheel_toggle", "gesture"
};
static const char click_names[5][8] = { "left", "right", "middle", "back", "forward" };
static const uint16_t click_cids[5] = { 0x0050, 0x0051, 0x0052, 0x0053, 0x0056 };
static const char mod_names[5][6] = { "cmd", "shift", "alt", "ctrl", "fn" };
static const uint32_t mod_bits[5] = { ML_MOD_CMD, ML_MOD_SHIFT, ML_MOD_ALT, ML_MOD_CTRL, ML_MOD_FN };
static const char wheel_names[4][8] = { "keep", "free", "ratchet", "smart" };
static const char gesture_keys[ML_G_COUNT][6] = { "tap", "up", "down", "left", "right" };

/* ---- small helpers ---- */

static int lookup(const char *s, size_t len, const char *tab, int stride, int n)
{
    for (int i = 0; i < n; i++) {
        const char *t = tab + i * stride;
        if (*t && strlen(t) == len && !memcmp(t, s, len))
            return i;
    }
    return -1;
}
#define LOOKUP(s, tab) lookup((s), strlen(s), (const char *)(tab), (int)sizeof((tab)[0]), \
                              (int)(sizeof(tab) / sizeof((tab)[0])))

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Optional '-', then 1+ decimal digits, nothing else. Clamped to lo..hi. */
static int num(const char *s, int lo, int hi, int *out)
{
    int neg = (*s == '-');
    long v = 0;
    s += neg;
    if (!*s)
        return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return -1;
        if (v < 100000000)
            v = v * 10 + (*s - '0');
    }
    *out = clampi((int)(neg ? -v : v), lo, hi);
    return 0;
}

/* Exactly n hex digits (n <= 8, either case) followed by end or `stop`. Returns value or -1. */
static long hexn(const char *s, int n, char stop)
{
    long v = 0;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        int d = (c >= '0' && c <= '9') ? c - '0' :
                (c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0)
            return -1;
        v = v * 16 + d;
    }
    return (s[n] == 0 || s[n] == stop) ? v : -1;
}

/* Device id of section 11: 1..ML_ID_LEN-1 chars of [0-9a-z-]. Returns its length, or 0. */
static size_t id_ok(const char *s)
{
    size_t n = strspn(s, "-0123456789abcdefghijklmnopqrstuvwxyz");
    return (s[n] || n >= ML_ID_LEN) ? 0 : n;
}

/* ---- paths, notify ---- */

const char *ml_dir(void)
{
    static char dir[PATH_MAX];
    if (!dir[0]) {
        const char *h = getenv("HOME");
        if (!h || !*h) {
            struct passwd *pw = getpwuid(getuid());
            h = pw ? pw->pw_dir : "/tmp";
        }
        snprintf(dir, sizeof dir, "%s/Library/Application Support/Mouselet", h);
    }
    return dir;
}

void ml_notify(const char *name) { notify_post(name); }

/* ---- file I/O ---- */

typedef void (*kv_fn)(char *key, char *val, void *ctx);

/* <dir>/<base> (id NULL) or <dir>/<base>-<id>. -1 for an invalid id: nothing may touch the disk. */
static int file_path(char *path, const char *base, const char *id)
{
    if (id && !id_ok(id))
        return -1;
    snprintf(path, PATH_MAX, id ? "%s/%s-%s" : "%s/%s", ml_dir(), base, id);
    return 0;
}

/* Read the file line by line; call fn for each "key=value" line of at most 127 bytes. */
static int read_kv(const char *base, const char *id, kv_fn fn, void *ctx)
{
    char path[PATH_MAX], buf[1024], line[128];
    int fd, len = 0, skip = 0;
    ssize_t r;

    if (file_path(path, base, id))
        return -1;
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    for (int done = 0; !done;) {
        r = read(fd, buf, sizeof buf);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {                   /* EOF or error: flush a last line without '\n' */
            buf[0] = '\n';
            r = 1;
            done = 1;
        }
        for (ssize_t i = 0; i < r; i++) {
            if (buf[i] != '\n') {
                if (len < 127)
                    line[len++] = buf[i];
                else
                    skip = 1;
                continue;
            }
            if (!skip && len > 0) {
                char *eq;
                if (line[len - 1] == '\r')
                    len--;
                line[len] = 0;
                if (line[0] != '#' && (eq = strchr(line, '=')) != NULL) {
                    *eq = 0;
                    fn(line, eq + 1, ctx);
                }
            }
            len = skip = 0;
        }
    }
    close(fd);
    return 0;
}

/* mkdir -p, each created component 0700. */
static void make_dir(const char *dir)
{
    char p[PATH_MAX];
    size_t n = strlen(dir);
    if (n >= sizeof p)
        return;
    memcpy(p, dir, n + 1);
    for (size_t i = 1; i <= n; i++) {
        if (p[i] == '/' || p[i] == 0) {
            char c = p[i];
            p[i] = 0;
            mkdir(p, 0700);
            p[i] = c;
        }
    }
}

/* Write <path>.tmp, then rename over <path>. */
static int write_atomic(const char *base, const char *id, const char *data, int len)
{
    char path[PATH_MAX], tmp[PATH_MAX];
    int fd, off = 0;

    if (file_path(path, base, id))
        return -1;
    make_dir(ml_dir());
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    while (off < len) {
        ssize_t w = write(fd, data + off, (size_t)(len - off));
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            break;
        off += (int)w;
    }
    if (close(fd) != 0 || off != len || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* Append formatted text to a fixed buffer; *n stays <= cap - 1. */
static void put(char *b, int cap, int *n, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void put(char *b, int cap, int *n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(b + *n, (size_t)(cap - *n), fmt, ap);
    va_end(ap);
    if (k > 0)
        *n = (*n + k < cap) ? *n + k : cap - 1;
}

/* ---- actions ---- */

int ml_action_parse(const char *t, ml_action *a)
{
    int i;
    memset(a, 0, sizeof *a);

    if ((i = LOOKUP(t, act_names)) >= 0) {
        a->type = (uint8_t)i;
        return 0;
    }
    if (!strncmp(t, "click:", 6)) {
        if ((i = LOOKUP(t + 6, click_names)) < 0)
            goto bad;
        a->type = ML_ACT_CLICK;
        a->arg = click_cids[i];
        return 0;
    }
    if (!strncmp(t, "key:", 4)) {
        const char *s = t + 4, *e = strchr(s, ':'), *lab;
        uint32_t mods = 0;
        int vk = 0, nd;
        size_t ll;

        if (!e || e == s)
            goto bad;
        if (!(e - s == 1 && *s == '-')) {
            for (;;) {
                const char *p = s;
                while (p < e && *p != '+')
                    p++;
                if ((i = lookup(s, (size_t)(p - s), (const char *)mod_names,
                                (int)sizeof mod_names[0], 5)) < 0)
                    goto bad;
                mods |= mod_bits[i];
                if (p == e)
                    break;
                s = p + 1;
            }
        }
        s = e + 1;
        for (nd = 0; s[nd] >= '0' && s[nd] <= '9'; nd++)
            vk = vk * 10 + (s[nd] - '0');
        if (nd < 1 || nd > 3 || s[nd] != ':' || vk > 127)
            goto bad;
        lab = s + nd + 1;
        ll = strlen(lab);
        if (ll < 1 || ll > 11)
            goto bad;
        for (size_t k = 0; k < ll; k++)
            if ((unsigned char)lab[k] < 0x20 || lab[k] == ':' || lab[k] == 0x7f)
                goto bad;
        a->type = ML_ACT_KEY;
        a->arg = (uint16_t)vk;
        a->mods = mods;
        memcpy(a->label, lab, ll + 1);
        return 0;
    }
bad:
    memset(a, 0, sizeof *a);
    return -1;
}

int ml_action_format(const ml_action *a, char *buf, int cap)
{
    char tmp[48];
    const char *s = "default";
    int n = 0;

    if (a->type == ML_ACT_CLICK) {
        for (int i = 0; i < 5; i++)
            if (click_cids[i] == a->arg) {
                put(tmp, sizeof tmp, &n, "click:%s", click_names[i]);
                s = tmp;
            }
    } else if (a->type == ML_ACT_KEY) {
        if (a->arg <= 127) {
            put(tmp, sizeof tmp, &n, "key:");
            for (int i = 0; i < 5; i++)
                if (a->mods & mod_bits[i])
                    put(tmp, sizeof tmp, &n, "%s+", mod_names[i]);
            if (n == 4)
                tmp[n++] = '-';
            else
                n--;                                    /* drop trailing '+' */
            put(tmp, sizeof tmp, &n, ":%u:", (unsigned)a->arg);
            int l0 = n;
            for (int i = 0; i < 11 && a->label[i]; i++) {
                unsigned char c = (unsigned char)a->label[i];
                tmp[n++] = (c < 0x20 || c == ':' || c == 0x7f) ? ';' : (char)c;
            }
            if (n == l0)
                tmp[n++] = '?';
            tmp[n] = 0;
            s = tmp;
        }
    } else if (a->type < 11 && act_names[a->type][0]) {
        s = act_names[a->type];
    }
    n = (int)strlen(s);
    if (n >= cap)
        return -1;
    memcpy(buf, s, (size_t)n + 1);
    return n;
}

/* ---- config ---- */

void ml_config_defaults(ml_config *c)
{
    memset(c, 0, sizeof *c);
    c->wheel_mode = ML_WHEEL_KEEP;
    c->ss_threshold = 12;
    c->wheel_invert = -1;
    c->autostart = 1;
    c->menubar = 1;
    for (int i = 0; i < ML_G_COUNT; i++)
        c->gesture[i].type = ML_ACT_NONE;
}

static int gesture_ok(const ml_action *a)
{
    return a->type != ML_ACT_DEFAULT && a->type != ML_ACT_CLICK && a->type != ML_ACT_GESTURE;
}

/* The scalar keys of section 4.1 plus `menubar` (section 12.3, right after autostart), in file
   order; they are the first CFG_N ints of ml_config. */
static const struct { char key[13]; int lo, hi; } cfg_keys[] = {
    { "dpi", 0, 65535 }, { "wheel_mode", ML_WHEEL_KEEP, ML_WHEEL_SMART }, { "ss_threshold", 1, 50 },
    { "wheel_torque", 0, 100 }, { "wheel_invert", -1, 1 }, { "autostart", 0, 1 }, { "menubar", 0, 1 },
};
#define CFG_N ((int)(sizeof cfg_keys / sizeof cfg_keys[0]))
#define CFG_WHEEL 1
typedef char cfg_layout_check[offsetof(ml_config, nbuttons) == CFG_N * sizeof(int) ? 1 : -1];

static void config_kv(char *k, char *v, void *ctx)
{
    ml_config *c = ctx;
    ml_action a;
    int n;

    for (int i = 0; i < CFG_N; i++) {
        if (!strcmp(k, cfg_keys[i].key)) {
            if (i == CFG_WHEEL ? (n = LOOKUP(v, wheel_names)) >= 0
                               : !num(v, cfg_keys[i].lo, cfg_keys[i].hi, &n))
                ((int *)c)[i] = n;
            return;
        }
    }
    if (!strncmp(k, "button.", 7)) {
        long cid = hexn(k + 7, 4, 0);
        if (cid < 0 || ml_action_parse(v, &a))
            return;
        for (n = 0; n < c->nbuttons && c->buttons[n].cid != cid; n++)
            ;
        if (n == ML_MAX_BUTTONS)
            return;
        if (n == c->nbuttons)
            c->nbuttons++;
        c->buttons[n].cid = (uint16_t)cid;
        c->buttons[n].act = a;
    } else if (!strncmp(k, "gesture.", 8)) {
        if ((n = LOOKUP(k + 8, gesture_keys)) >= 0 && !ml_action_parse(v, &a) && gesture_ok(&a))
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
    char b[2048], act[48];
    int n = 0, nb = clampi(c->nbuttons, 0, ML_MAX_BUTTONS);

    for (int i = 0; i < CFG_N; i++) {
        int v = clampi(((const int *)c)[i], cfg_keys[i].lo, cfg_keys[i].hi);
        if (i == CFG_WHEEL)
            put(b, sizeof b, &n, "%s=%s\n", cfg_keys[i].key, wheel_names[v]);
        else
            put(b, sizeof b, &n, "%s=%d\n", cfg_keys[i].key, v);
    }
    for (int i = 0; i < nb; i++) {
        ml_action_format(&c->buttons[i].act, act, sizeof act);
        put(b, sizeof b, &n, "button.%04x=%s\n", c->buttons[i].cid, act);
    }
    for (int i = 0; i < ML_G_COUNT; i++) {
        if (gesture_ok(&c->gesture[i]))
            ml_action_format(&c->gesture[i], act, sizeof act);
        else
            strcpy(act, "none");
        put(b, sizeof b, &n, "gesture.%s=%s\n", gesture_keys[i], act);
    }
    return write_atomic("config", id, b, n);
}

static int needs_post(const ml_action *a)
{
    return a->type == ML_ACT_KEY || a->type == ML_ACT_DESKTOP_LEFT || a->type == ML_ACT_DESKTOP_RIGHT;
}

int ml_config_needs_post(const ml_config *c)
{
    int g = 0, nb = clampi(c->nbuttons, 0, ML_MAX_BUTTONS);
    for (int i = 0; i < nb; i++) {
        if (needs_post(&c->buttons[i].act))
            return 1;
        g |= c->buttons[i].act.type == ML_ACT_GESTURE;
    }
    for (int i = 0; g && i < ML_G_COUNT; i++)
        if (needs_post(&c->gesture[i]))
            return 1;
    return 0;
}

/* ---- status ---- */

enum { T_INT, T_NAME, T_HEX, T_WHEEL, T_BUTTONS, T_DEVICES };
#define SK(k, t) { #k, t, (uint8_t)offsetof(ml_status, k) }
static const struct { char key[13]; uint8_t type, off; } st_keys[] = {
    SK(pid, T_INT), SK(perm_input, T_INT), SK(perm_post, T_INT), SK(devices, T_DEVICES),
    SK(connected, T_INT),
    /* device keys from here on (index >= ST_DEVICE) */
    SK(name, T_NAME), SK(battery, T_INT), SK(charging, T_INT),
    SK(dpi, T_INT), SK(dpi_min, T_INT), SK(dpi_max, T_INT), SK(dpi_step, T_INT),
    SK(dpi_default, T_INT), SK(ss_feature, T_HEX), SK(wheel_mode, T_WHEEL),
    SK(ss_threshold, T_INT), SK(torque_cap, T_INT), SK(wheel_torque, T_INT),
    SK(invert_cap, T_INT), SK(wheel_invert, T_INT), SK(buttons, T_BUTTONS),
};
#define ST_N ((int)(sizeof st_keys / sizeof st_keys[0]))
#define ST_DEVICE 5
typedef char st_off_check[offsetof(ml_status, devices) < 256 ? 1 : -1];

static void status_kv(char *k, char *v, void *ctx)
{
    ml_status *s = ctx;
    int i, n;
    for (i = 0; i < ST_N && strcmp(k, st_keys[i].key); i++)
        ;
    if (i == ST_N)
        return;
    char *f = (char *)s + st_keys[i].off;
    switch (st_keys[i].type) {
    case T_INT:
        if (!num(v, -1000000000, 1000000000, &n)) *(int *)f = n;
        break;
    case T_NAME:
        n = (int)strlen(v);
        n = n > 47 ? 47 : n;
        memcpy(f, v, (size_t)n);
        f[n] = 0;
        break;
    case T_HEX: {
        long x = -1;
        size_t l = strlen(v);
        if (l >= 1 && l <= 8) x = hexn(v, (int)l, 0);
        if (x >= 0) *(int *)f = (int)x;
        break;
    }
    case T_WHEEL:
        n = LOOKUP(v, wheel_names);
        *(int *)f = n > 0 ? n : ML_WHEEL_KEEP;
        break;
    case T_BUTTONS:
        s->nbuttons = 0;
        while (*v && s->nbuttons < ML_MAX_BUTTONS) {
            long cid = hexn(v, 4, ',');
            if (cid < 0) break;
            s->buttons[s->nbuttons++] = (uint16_t)cid;
            v += 4;
            if (*v == ',') v++;
        }
        break;
    case T_DEVICES:                 /* ids failing id_ok are skipped */
        s->ndevices = 0;
        for (char *t; (t = strsep(&v, ",")) && s->ndevices < ML_MAX_DEVICES;)
            if ((n = (int)id_ok(t)))
                memcpy(s->devices[s->ndevices++], t, (size_t)n + 1);
        break;
    }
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

    put(b, sizeof b, &n, "version=1\n");
    for (int i = 0; i < ST_N; i++) {
        const char *f = (const char *)s + st_keys[i].off;
        int on = s->connected || i < ST_DEVICE;
        int v = *(const int *)f;   /* not used for T_NAME / T_BUTTONS */
        put(b, sizeof b, &n, "%s=", st_keys[i].key);
        switch (st_keys[i].type) {
        case T_INT:
            put(b, sizeof b, &n, "%d", on ? v : 0);
            break;
        case T_NAME:
            if (on) put(b, sizeof b, &n, "%.47s", f);
            break;
        case T_HEX:
            put(b, sizeof b, &n, "%x", on ? (unsigned)v : 0u);
            break;
        case T_WHEEL:
            if (on && v > ML_WHEEL_KEEP && v <= ML_WHEEL_SMART) put(b, sizeof b, &n, "%s", wheel_names[v]);
            break;
        case T_BUTTONS:
            for (int j = 0; on && j < clampi(s->nbuttons, 0, ML_MAX_BUTTONS); j++)
                put(b, sizeof b, &n, j ? ",%04x" : "%04x", s->buttons[j]);
            break;
        case T_DEVICES:             /* written empty in status-<id> (section 11.2) */
            for (int j = 0; !id && j < clampi(s->ndevices, 0, ML_MAX_DEVICES); j++)
                put(b, sizeof b, &n, &",%.31s"[!j], s->devices[j]);
            break;
        }
        put(b, sizeof b, &n, "\n");
    }
    return write_atomic("status", id, b, n);
}
