/* daemon.c - IOHID device handling, HID++ 2.0, apply config, events (DESIGN.md sections 3, 5, 6, 11).
   One thread. Nothing is polled: the process sleeps in CFRunLoopRun until a HID++ report, a
   device match/removal, a reload notification or a signal arrives. Up to ML_MAX_DEVICES mice,
   each in its own struct mouse; still only one HID++ call in flight, made only from work(). */
#include "mouselet.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>


#define SWID  0x0B
#define RPC   CFSTR("MLRPC")

/* Per-mouse pending bits, handled by work() in this order. */
enum { P_SETUP = 1, P_RELOAD = 2, P_APPLY = 4, P_TOGGLE = 8, P_STATUS = 16 };
/* Global pending bits: EXIT first; G_STATUS rewrites the global status file. */
enum { G_EXIT = 1, G_RELOAD = 2, G_STATUS = 4 };

/* Device part of ml_status (name .. buttons), kept per mouse and copied out to write status-<id>. */
typedef struct {
    char name[48];
    int  battery, charging, dpi, dpi_min, dpi_max, dpi_step, dpi_default, ss_feature, wheel_mode,
         ss_threshold, torque_cap, wheel_torque, invert_cap, wheel_invert, nbuttons;
    uint16_t buttons[ML_MAX_BUTTONS];
} dstat;
typedef char dstat_check[sizeof(dstat) == offsetof(ml_status, ndevices) - offsetof(ml_status, name) &&
                         offsetof(dstat, buttons) == offsetof(ml_status, buttons) - offsetof(ml_status, name) ? 1 : -1];

/* An action without its label (the daemon never needs it). */
typedef struct { uint8_t type; uint16_t arg; uint32_t mods; } act;
extern void ml_action_run(const act *a);   /* actions.c; same struct there */

struct mouse {
    IOHIDDeviceRef dev;             /* retained; 0 = free slot */
    IOHIDQueueRef queue;
    IOHIDElementRef el_data, el_trig;
    dstat st;
    act btn[ML_MAX_BUTTONS];        /* effective action of st.buttons[k] (section 5.5 fallbacks applied) */
    act gest[ML_G_COUNT];
    int gx, gy;
    unsigned seq;                   /* match order, for `devices` */
    uint16_t dpi_list[8];           /* discrete DPI list when no step */
    uint8_t last[20];               /* last 0x11 report, r[0] = 0x11 */
    /* cleared together by clear_features(): held .. raw_ok */
    uint16_t held[4], g_cid, batt_id;
    uint8_t f_reprog, f_dpi, f_wheel, f_wds, f_batt, f_ss;   /* feature indices, 0 = absent */
    uint8_t dpi_n;
    uint8_t clicks;                 /* bit c - 0x50: control c exists (click: targets 0x50..0x56) */
    uint8_t raw_ok;                 /* bit k: st.buttons[k] supports rawXY */
    uint8_t pend, open, ready, g_fired, idx;
    char id[ML_ID_LEN];
};

static int verbose, pid, perm_in, perm_post;
static unsigned gpend, seqno;
static CFRunLoopRef rl;
static CFRunLoopSourceRef work_src;
static struct mouse mice[ML_MAX_DEVICES];
static uint8_t rbuf[64];            /* fallback report-callback buffer; callbacks run one at a time */

/* rpc: rpc_m is the mouse being asked while a call waits, else 0 */
static struct mouse *rpc_m;
static int rpc_got;
static uint8_t want_f, want_fn, rpc_rep[20];

#define FOR_MICE(m) for (m = mice; m < mice + ML_MAX_DEVICES; m++)
#define LOG(...) do { if (verbose) fprintf(stderr, __VA_ARGS__); } while (0)

static void hexlog(struct mouse *m, const char *tag, const uint8_t *r)
{
    int i;
    if (!verbose)
        return;
    fprintf(stderr, "%d%s", m->idx, tag);
    for (i = 0; i < 20; i++)
        fprintf(stderr, " %02x", r[i]);
    fputc('\n', stderr);
}

/* m == 0: global bits. */
static void post(struct mouse *m, unsigned bits)
{
    if (m)
        m->pend |= bits;
    else
        gpend |= bits;
    CFRunLoopSourceSignal(work_src);
    CFRunLoopWakeUp(rl);
}

static void set_ready(struct mouse *m, int v)
{
    if (m->ready != v) {
        m->ready = v;
        post(0, G_STATUS);
    }
}

/* ---------------------------------------------------------------- actions */

static int has(const uint16_t *set, int n, uint16_t c)
{
    while (n--)
        if (set[n] == c)
            return 1;
    return 0;
}

/* ml_action_run ignores DEFAULT, NONE, CLICK and GESTURE. */
static void run_act(struct mouse *m, const act *a)
{
    if (a->type == ML_ACT_WHEEL_TOGGLE)
        post(m, P_TOGGLE);
    else
        ml_action_run(a);
}

static void press(struct mouse *m, uint16_t c)
{
    int k;
    for (k = 0; k < m->st.nbuttons; k++) {
        if (m->st.buttons[k] != c)
            continue;
        if (m->btn[k].type == ML_ACT_GESTURE) {
            if (!m->g_cid) {
                m->g_cid = c;
                m->gx = m->gy = m->g_fired = 0;
            }
        } else {
            run_act(m, &m->btn[k]);
        }
        return;
    }
}

static void release(struct mouse *m, uint16_t c)
{
    if (c && c == m->g_cid) {
        if (!m->g_fired)
            run_act(m, &m->gest[ML_G_TAP]);
        m->g_cid = 0;
    }
}

static void ev_buttons(struct mouse *m, const uint8_t *r)
{
    uint16_t now[4];
    int i;
    for (i = 0; i < 4; i++)
        now[i] = (uint16_t)(r[4 + 2 * i] << 8 | r[5 + 2 * i]);
    for (i = 0; i < 4; i++)
        if (now[i] && !has(m->held, 4, now[i]))
            press(m, now[i]);
    for (i = 0; i < 4; i++)
        if (m->held[i] && !has(now, 4, m->held[i]))
            release(m, m->held[i]);
    memcpy(m->held, now, sizeof now);
}

static void ev_rawxy(struct mouse *m, const uint8_t *r)
{
    int thr, ax, ay, s;
    if (!m->g_cid || m->g_fired)
        return;
    m->gx += (int16_t)(r[4] << 8 | r[5]);
    m->gy += (int16_t)(r[6] << 8 | r[7]);
    thr = m->st.dpi / 4 > 100 ? m->st.dpi / 4 : 100;
    ax = m->gx < 0 ? -m->gx : m->gx;
    ay = m->gy < 0 ? -m->gy : m->gy;
    if ((ax > ay ? ax : ay) < thr)
        return;
    if (ax >= ay)
        s = m->gx < 0 ? ML_G_LEFT : ML_G_RIGHT;
    else
        s = m->gy < 0 ? ML_G_UP : ML_G_DOWN;
    m->g_fired = 1;
    run_act(m, &m->gest[s]);
}

static void ev_battery(struct mouse *m, const uint8_t *r)
{
    m->st.battery = r[4] <= 100 ? r[4] : -1;
    m->st.charging = r[6] >= 1 && r[6] <= (m->batt_id == 0x1004 ? 3 : 4);
}

/* ---------------------------------------------------------------- input */

static void on_report(struct mouse *m, const uint8_t *r)
{
    uint8_t f = r[2], ev;
    if (r[0] != 0x11 || r[1] != 0xFF)
        return;
    if (m == rpc_m && !rpc_got &&
        ((f == want_f && r[3] == want_fn) || (f == 0xFF && r[3] == want_f && r[4] == want_fn))) {
        memcpy(rpc_rep, r, 20);
        rpc_got = f == 0xFF ? 2 : 1;
        hexlog(m, "<-", r);
        CFRunLoopStop(rl);
        return;
    }
    if (f == 0xFF || (r[3] & 0x0F))
        return;                     /* error reply, another program's reply, or not ours */
    hexlog(m, "ev", r);
    ev = r[3] >> 4;
    if (!f)
        return;
    if (f == m->f_reprog) {
        if (ev == 0)
            ev_buttons(m, r);
        else if (ev == 1)
            ev_rawxy(m, r);
    } else if (f == m->f_batt && ev == 0) {
        ev_battery(m, r);
        post(m, P_STATUS);
    } else if (f == m->f_wds && ev == 0) {
        post(m, P_APPLY);
    }
}

static void queue_cb(void *ctx, IOReturn res, void *sender)
{
    struct mouse *m = ctx;
    IOHIDValueRef v;
    while ((v = IOHIDQueueCopyNextValueWithTimeout(m->queue, 0))) {
        IOHIDElementRef e = IOHIDValueGetElement(v);
        if (e == m->el_data) {
            if (IOHIDValueGetLength(v) >= 19)
                memcpy(m->last + 1, IOHIDValueGetBytePtr(v), 19);
        } else if (e == m->el_trig) {
            uint8_t r[20];
            memcpy(r, m->last, 20);
            on_report(m, r);
        }
        CFRelease(v);
    }
}

static void report_cb(void *ctx, IOReturn res, void *sender, IOHIDReportType t, uint32_t id,
                      uint8_t *rep, CFIndex len)
{
    if (id == 0x11 && len >= 20)
        on_report(ctx, rep);
}

/* ---------------------------------------------------------------- device */

static void clear_features(struct mouse *m)
{
    memset(m->held, 0, offsetof(struct mouse, pend) - offsetof(struct mouse, held));
}

static void dev_close(struct mouse *m)
{
    if (m->queue) {
        IOHIDQueueStop(m->queue);
        IOHIDQueueUnscheduleFromRunLoop(m->queue, rl, kCFRunLoopCommonModes);
        CFRelease(m->queue);
        m->queue = 0;
    } else if (m->open) {
        IOHIDDeviceRegisterInputReportCallback(m->dev, rbuf, sizeof rbuf, 0, 0);
        IOHIDDeviceUnscheduleFromRunLoop(m->dev, rl, kCFRunLoopCommonModes);
    }
    if (m->open)
        IOHIDDeviceClose(m->dev, kIOHIDOptionsTypeNone);
    m->open = 0;
    m->el_data = m->el_trig = 0;
    clear_features(m);
    set_ready(m, 0);
    post(m, P_STATUS);
}

static void find_elements(struct mouse *m)
{
    CFArrayRef els = IOHIDDeviceCopyMatchingElements(m->dev, 0, kIOHIDOptionsTypeNone);
    CFIndex i, n = els ? CFArrayGetCount(els) : 0;
    for (i = 0; i < n; i++) {
        IOHIDElementRef e = (IOHIDElementRef)CFArrayGetValueAtIndex(els, i);
        IOHIDElementType t;
        if (IOHIDElementGetReportID(e) != 0x11)
            continue;
        t = IOHIDElementGetType(e);
        if (t == kIOHIDElementTypeInput_NULL && IOHIDElementGetUsage(e) == 0xFFFFFFFF)
            m->el_trig = e;
        else if (!m->el_data && t >= kIOHIDElementTypeInput_Misc && t <= kIOHIDElementTypeInput_ScanCodes &&
                 IOHIDElementGetUsagePage(e) == 0xFF43 && IOHIDElementGetReportSize(e) == 8 &&
                 IOHIDElementGetReportCount(e) == 19)
            m->el_data = e;
    }
    /* The device keeps its elements alive after the array is released (q2 pattern). */
    if (els) CFRelease(els);
}

static void start_input(struct mouse *m)
{
    find_elements(m);
    m->last[0] = 0x11;
    if (m->el_data && m->el_trig) {
        IOHIDValueRef v = 0;
        if (IOHIDDeviceGetValue(m->dev, m->el_data, &v) == kIOReturnSuccess && v && IOHIDValueGetLength(v) >= 19)
            memcpy(m->last + 1, IOHIDValueGetBytePtr(v), 19);
        m->queue = IOHIDQueueCreate(0, m->dev, 16, kIOHIDOptionsTypeNone);
        if (m->queue) {
            IOHIDQueueAddElement(m->queue, m->el_data);
            IOHIDQueueAddElement(m->queue, m->el_trig);
            IOHIDQueueRegisterValueAvailableCallback(m->queue, queue_cb, m);
            IOHIDQueueScheduleWithRunLoop(m->queue, rl, kCFRunLoopCommonModes);
            IOHIDQueueStart(m->queue);
        }
    }
    if (!m->queue) {
        m->el_data = m->el_trig = 0;
        IOHIDDeviceRegisterInputReportCallback(m->dev, rbuf, sizeof rbuf, report_cb, m);
        IOHIDDeviceScheduleWithRunLoop(m->dev, rl, kCFRunLoopCommonModes);
    }
}

/* ---------------------------------------------------------------- HID++ */

static void wait_rpc(struct mouse *m, double secs)
{
    CFAbsoluteTime end = CFAbsoluteTimeGetCurrent() + secs;
    double rem;
    while (!rpc_got && m->open && (rem = end - CFAbsoluteTimeGetCurrent()) > 0)
        if (CFRunLoopRunInMode(RPC, rem, false) == kCFRunLoopRunFinished)
            break;
}

/* Section 5.2. Returns 0, -1 (gone / timeout) or -(100 + HID++ error code).
   Only a reply from m is accepted; other mice's events meanwhile set their own pending bits. */
static int call(struct mouse *m, uint8_t feat, uint8_t fn, const uint8_t *p, int n, uint8_t *rep)
{
    uint8_t o[20] = { 0x11, 0xFF, feat, (uint8_t)(fn << 4 | SWID) };
    int tries = 0, busy = 0;
    if (n)
        memcpy(o + 4, p, n);
    for (;;) {
        if (!m->open)
            return -1;
        want_f = feat;
        want_fn = o[3];
        rpc_got = 0;
        hexlog(m, "->", o);
        if (IOHIDDeviceSetReport(m->dev, kIOHIDReportTypeOutput, 0x11, o, 20) != kIOReturnSuccess) {
            dev_close(m);
            return -1;
        }
        rpc_m = m;
        wait_rpc(m, 1.0);
        rpc_m = 0;
        if (rpc_got == 1) {
            memcpy(rep, rpc_rep, 20);
            return 0;
        }
        if (rpc_got == 2) {
            if (rpc_rep[5] == 8 && busy++ < 3) {
                rpc_got = 0;
                wait_rpc(m, 0.05);
                continue;
            }
            return -(100 + rpc_rep[5]);
        }
        if (++tries >= 2)
            return -1;
    }
}

static uint8_t feature(struct mouse *m, uint16_t id)
{
    uint8_t p[2] = { (uint8_t)(id >> 8), (uint8_t)id }, r[20];
    uint8_t idx = call(m, 0, 0, p, 2, r) ? 0 : r[4];
    LOG("%d feature %04x -> idx 0x%02x\n", m->idx, id, idx);
    return idx;
}

static int snap_dpi(struct mouse *m, int v)
{
    dstat *st = &m->st;
    int i, best;
    if (v < st->dpi_min) v = st->dpi_min;
    if (v > st->dpi_max) v = st->dpi_max;
    if (st->dpi_step)
        return st->dpi_min + (v - st->dpi_min + st->dpi_step / 2) / st->dpi_step * st->dpi_step;
    for (best = m->dpi_list[0], i = 1; i < m->dpi_n; i++)
        if (abs(m->dpi_list[i] - v) < abs(best - v))
            best = m->dpi_list[i];
    return best;
}

static void read_caps(struct mouse *m)
{
    dstat *st = &m->st;
    uint8_t p[1] = { 0 }, r[20];
    int i, n;

    st->dpi_min = st->dpi_max = st->dpi_step = 0;
    if (m->f_dpi && !call(m, m->f_dpi, 1, p, 1, r)) {
        for (i = 5; i + 1 < 20; i += 2) {
            int w = r[i] << 8 | r[i + 1];
            if (!w)
                break;
            if (w >= 0xE000) {
                st->dpi_step = w - 0xE000;
                continue;
            }
            if (!st->dpi_min || w < st->dpi_min) st->dpi_min = w;
            if (w > st->dpi_max) st->dpi_max = w;
            if (m->dpi_n < 8) m->dpi_list[m->dpi_n++] = (uint16_t)w;
        }
    }
    st->torque_cap = 0;
    if (st->ss_feature == 0x2111 && !call(m, m->f_ss, 0, 0, 0, r))
        st->torque_cap = r[4] & 1;
    st->invert_cap = 0;
    if (m->f_wheel && !call(m, m->f_wheel, 0, 0, 0, r))
        st->invert_cap = (r[5] & 0x08) != 0;

    st->nbuttons = 0;
    if (m->f_reprog && !call(m, m->f_reprog, 0, 0, 0, r)) {
        n = r[4];
        for (i = 0; i < n; i++) {
            uint8_t q[1] = { (uint8_t)i };
            unsigned cid;
            if (call(m, m->f_reprog, 1, q, 1, r))
                continue;
            cid = r[4] << 8 | r[5];
            if (cid - 0x50 < 8)
                m->clicks |= 1 << (cid - 0x50);
            if ((r[8] & 0x30) == 0x30 && !(r[8] & 0x80) && st->nbuttons < ML_MAX_BUTTONS) {
                m->raw_ok |= (r[12] & 1) << st->nbuttons;
                st->buttons[st->nbuttons++] = (uint16_t)cid;
            }
        }
    }
}

static void read_ss(struct mouse *m)
{
    dstat *st = &m->st;
    uint8_t r[20];
    if (!m->f_ss || call(m, m->f_ss, st->ss_feature == 0x2111 ? 1 : 0, 0, 0, r))
        return;
    st->wheel_mode = r[4] == 1 ? ML_WHEEL_FREE : r[5] == 0xFF ? ML_WHEEL_RATCHET : ML_WHEEL_SMART;
    st->ss_threshold = r[5] < 1 ? 1 : r[5] > 50 ? 50 : r[5];
    st->wheel_torque = st->torque_cap ? (r[6] < 1 ? 1 : r[6] > 100 ? 100 : r[6]) : 0;
}

static void read_state(struct mouse *m)
{
    uint8_t p[1] = { 0 }, r[20];
    if (m->f_dpi && !call(m, m->f_dpi, 2, p, 1, r)) {
        m->st.dpi = r[5] << 8 | r[6];
        m->st.dpi_default = r[7] << 8 | r[8];
    }
    read_ss(m);
    if (m->f_wheel && !call(m, m->f_wheel, 1, 0, 0, r))
        m->st.wheel_invert = (r[4] & 0x04) != 0;
    if (m->f_batt && !call(m, m->f_batt, m->batt_id == 0x1004 ? 1 : 0, 0, 0, r))
        ev_battery(m, r);
}

static void set_reporting(struct mouse *m, uint16_t cid, uint8_t flags, uint16_t remap)
{
    uint8_t p[6] = { (uint8_t)(cid >> 8), (uint8_t)cid, flags, (uint8_t)(remap >> 8), (uint8_t)remap, 0 }, r[20];
    call(m, m->f_reprog, 3, p, 6, r);
}

static void copy_act(act *d, const ml_action *s)
{
    d->type = s->type;
    d->arg = s->arg;
    d->mods = s->mods;
}

/* Load this mouse's config (falling back to the global template, section 11.2) and apply it. */
static void apply(struct mouse *m)
{
    static const ml_action dflt;
    dstat *st = &m->st;
    ml_config cfg;
    uint8_t p[3], r[20];
    int k, i;

    if (ml_config_load(m->id, &cfg) < 0)
        ml_config_load(NULL, &cfg);
    if (cfg.dpi && m->f_dpi && st->dpi_max) {
        int v = snap_dpi(m, cfg.dpi);
        p[0] = 0; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)v;
        call(m, m->f_dpi, 3, p, 3, r);
    }
    if (m->f_ss) {
        uint8_t t = 0;
        if (st->ss_feature == 0x2111 && st->torque_cap && cfg.wheel_torque >= 1 && cfg.wheel_torque <= 100)
            t = (uint8_t)cfg.wheel_torque;
        p[2] = t;
        if (cfg.wheel_mode != ML_WHEEL_KEEP) {
            p[0] = cfg.wheel_mode == ML_WHEEL_FREE ? 1 : 2;
            p[1] = cfg.wheel_mode == ML_WHEEL_FREE ? 0 : cfg.wheel_mode == ML_WHEEL_RATCHET ? 0xFF
                 : (uint8_t)cfg.ss_threshold;
            call(m, m->f_ss, st->ss_feature == 0x2111 ? 2 : 1, p, 3, r);
        } else if (t) {
            p[0] = p[1] = 0;
            call(m, m->f_ss, 2, p, 3, r);
        }
    }
    if (cfg.wheel_invert != -1 && st->invert_cap) {
        p[0] = cfg.wheel_invert ? 0x04 : 0x00;
        call(m, m->f_wheel, 2, p, 1, r);
    }
    for (k = 0; k < st->nbuttons; k++) {
        uint16_t c = st->buttons[k];
        const ml_action *a = &dflt;
        int t;
        for (i = 0; i < cfg.nbuttons; i++)
            if (cfg.buttons[i].cid == c)
                a = &cfg.buttons[i].act;
        if ((a->type == ML_ACT_CLICK && !((unsigned)a->arg - 0x50 < 8 && m->clicks >> (a->arg - 0x50) & 1)) ||
            (a->type == ML_ACT_GESTURE && !(m->raw_ok >> k & 1)))
            a = &dflt;
        copy_act(&m->btn[k], a);
        t = a->type;
        set_reporting(m, c, t == ML_ACT_GESTURE ? 0x33 : t == ML_ACT_DEFAULT || t == ML_ACT_CLICK ? 0x22 : 0x23,
                      t == ML_ACT_CLICK ? a->arg : c);
    }
    for (i = 0; i < ML_G_COUNT; i++)
        copy_act(&m->gest[i], &cfg.gesture[i]);
    m->g_cid = 0;                   /* the held gesture button may have been reassigned */
}

static void refresh_perms(void)
{
    int a = IOHIDCheckAccess(kIOHIDRequestTypeListenEvent) == kIOHIDAccessTypeGranted;
    int b = IOHIDCheckAccess(kIOHIDRequestTypePostEvent) == kIOHIDAccessTypeGranted;
    if (a != perm_in || b != perm_post) {
        perm_in = a;
        perm_post = b;
        post(0, G_STATUS);
    }
}

static void setup(struct mouse *m)
{
    IOReturn r;
    CFTypeRef name;

    if (!m->open) {
        r = IOHIDDeviceOpen(m->dev, kIOHIDOptionsTypeNone);
        LOG("%d %s IOHIDDeviceOpen = 0x%x\n", m->idx, m->id, r);
        refresh_perms();
        if (r != kIOReturnSuccess) {
            post(m, P_STATUS);
            return;
        }
        m->open = 1;
        start_input(m);
    }
    clear_features(m);
    memset(&m->st, 0, sizeof m->st);
    m->st.battery = -1;

    m->f_reprog = feature(m, 0x1B04);
    if (!m->open)
        return;                     /* lost during the first request */
    m->f_dpi = feature(m, 0x2201);
    m->f_wheel = feature(m, 0x2121);
    m->f_wds = feature(m, 0x1D4B);
    m->batt_id = 0x1004;
    if (!(m->f_batt = feature(m, 0x1004)) && (m->f_batt = feature(m, 0x1000)))
        m->batt_id = 0x1000;
    m->st.ss_feature = 0x2111;
    if (!(m->f_ss = feature(m, 0x2111)))
        m->st.ss_feature = (m->f_ss = feature(m, 0x2110)) ? 0x2110 : 0;

    read_caps(m);
    apply(m);
    read_state(m);

    name = IOHIDDeviceGetProperty(m->dev, CFSTR(kIOHIDProductKey));
    if (name && CFGetTypeID(name) == CFStringGetTypeID())
        CFStringGetCString((CFStringRef)name, m->st.name, sizeof m->st.name, kCFStringEncodingUTF8);
    set_ready(m, m->open);
    post(m, P_STATUS);
}

static void wheel_toggle(struct mouse *m)
{
    uint8_t p[3] = { 0, 0, 0 }, r[20];
    int v2 = m->st.ss_feature == 0x2111;
    if (!m->f_ss || call(m, m->f_ss, v2, 0, 0, r))
        return;
    p[0] = r[4] == 2 ? 1 : 2;
    call(m, m->f_ss, v2 + 1, p, 3, r);
    read_ss(m);
    post(m, P_STATUS);
}

static void unlink_status(struct mouse *m)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/status-%s", ml_dir(), m->id);
    unlink(path);
}

/* m: write status-<id> (or unlink it if m is not set up). m == 0: write the global status. */
static void save(struct mouse *m)
{
    ml_status s;
    struct mouse *x, *b;
    unsigned last = 0;

    if (m && !m->ready) {
        unlink_status(m);
        return;
    }
    memset(&s, 0, sizeof s);
    s.pid = pid;
    s.perm_input = perm_in;
    s.perm_post = perm_post;
    if (m) {
        memcpy(s.name, &m->st, sizeof m->st);
        s.connected = 1;
        ml_status_save(m->id, &s);
        return;
    }
    for (;;) {                      /* devices, in match order */
        b = 0;
        FOR_MICE(x)
            if (x->ready && x->seq > last && (!b || x->seq < b->seq))
                b = x;
        if (!b)
            break;
        memcpy(s.devices[s.ndevices++], b->id, ML_ID_LEN);
        last = b->seq;
    }
    ml_status_save(NULL, &s);
}

static void do_exit(void)
{
    struct mouse *m;
    int k;
    FOR_MICE(m) {
        if (m->open && m->f_reprog)
            for (k = 0; k < m->st.nbuttons; k++)
                set_reporting(m, m->st.buttons[k], 0x22, m->st.buttons[k]);
        if (m->dev)
            unlink_status(m);
        m->ready = 0;
    }
    pid = 0;
    refresh_perms();
    save(0);
    ml_notify(ML_NOTE_STATUS);
    exit(0);
}

/* ---------------------------------------------------------------- work */

/* One step at a time, so EXIT is seen between any two steps; mice in slot order. */
static void work(void *info)
{
    struct mouse *m;
    int note = 0;
    for (;;) {
        if (gpend & G_EXIT)
            do_exit();
        if (gpend & G_RELOAD) {
            gpend &= ~G_RELOAD;
            refresh_perms();
            FOR_MICE(m)
                if (m->dev)
                    m->pend |= P_RELOAD;
        }
        FOR_MICE(m)
            if (m->pend)
                break;
        if (m < mice + ML_MAX_DEVICES) {
            unsigned p = m->pend;
            if (p & P_SETUP) {
                m->pend &= ~P_SETUP;
                setup(m);
            } else if (p & (P_RELOAD | P_APPLY)) {
                m->pend &= ~(P_RELOAD | P_APPLY);
                if (m->ready) {
                    apply(m);
                    read_state(m);
                    m->pend |= P_STATUS;
                } else if (p & P_RELOAD) {
                    setup(m);       /* held but not open (permission) or set-up failed: retry */
                }
            } else if (p & P_TOGGLE) {
                m->pend &= ~P_TOGGLE;
                wheel_toggle(m);
            } else {
                m->pend &= ~P_STATUS;
                save(m);
                note = 1;
            }
        } else if (gpend & G_STATUS) {
            gpend &= ~G_STATUS;
            save(0);
            note = 1;
        } else {
            break;
        }
    }
    if (note)
        ml_notify(ML_NOTE_STATUS);
}

/* ---------------------------------------------------------------- callbacks */

static long long prop(IOHIDDeviceRef d, CFStringRef key)
{
    long long v = 0;
    CFTypeRef n = IOHIDDeviceGetProperty(d, key);
    if (n && CFGetTypeID(n) == CFNumberGetTypeID())
        CFNumberGetValue((CFNumberRef)n, kCFNumberLongLongType, &v);
    return v;
}

/* Section 11.1: <ProductID 4 hex>-<SerialNumber lower-cased, [0-9a-z] only>, or LocationID if empty. */
static void make_id(IOHIDDeviceRef d, char *id)
{
    char s[128], *p, c;
    int n = snprintf(id, ML_ID_LEN, "%04x-", (unsigned)prop(d, CFSTR(kIOHIDProductIDKey)) & 0xFFFF);
    CFTypeRef sn = IOHIDDeviceGetProperty(d, CFSTR(kIOHIDSerialNumberKey));
    if (!sn || CFGetTypeID(sn) != CFStringGetTypeID() ||
        !CFStringGetCString((CFStringRef)sn, s, sizeof s, kCFStringEncodingUTF8))
        s[0] = 0;
    for (p = s; (c = *p) && n < ML_ID_LEN - 1; p++)
        if ((unsigned)(c - '0') < 10 || (unsigned)((c | 0x20) - 'a') < 26)
            id[n++] = c | 0x20;     /* digits already have bit 5 set */
    id[n] = 0;
    if (n == 5)
        snprintf(id + 5, ML_ID_LEN - 5, "%08x", (unsigned)prop(d, CFSTR(kIOHIDLocationIDKey)));
}

static void matched(void *ctx, IOReturn res, void *sender, IOHIDDeviceRef d)
{
    struct mouse *m, *f = 0;
    char id[ML_ID_LEN];
    if (prop(d, CFSTR(kIOHIDPrimaryUsagePageKey)) != 1 || prop(d, CFSTR(kIOHIDPrimaryUsageKey)) != 2)
        return;
    make_id(d, id);
    FOR_MICE(m) {
        if (m->dev && !strcmp(m->id, id))
            return;                 /* same id already open */
        if (!m->dev && !f)
            f = m;
    }
    LOG("match %s\n", id);
    if (!f)
        return;                     /* ML_MAX_DEVICES already open */
    f->idx = (uint8_t)(f - mice);
    f->dev = (IOHIDDeviceRef)CFRetain(d);
    memcpy(f->id, id, ML_ID_LEN);
    f->seq = ++seqno;
    post(f, P_SETUP);
}

/* Nothing to undo on a device that is gone: free the slot. Never runs during a call (default mode). */
static void removed(void *ctx, IOReturn res, void *sender, IOHIDDeviceRef d)
{
    struct mouse *m;
    FOR_MICE(m)
        if (m->dev == d) {
            dev_close(m);
            unlink_status(m);
            CFRelease(d);
            memset(m, 0, sizeof *m);
        }
}

static void reload_cb(CFNotificationCenterRef c, void *o, CFStringRef n, const void *obj, CFDictionaryRef info)
{
    post(0, G_RELOAD);
}

static void sig_cb(void *ctx)
{
    post(0, G_EXIT);
}

static CFNumberRef num(int v)
{
    return CFNumberCreate(0, kCFNumberIntType, &v);
}

/* ---------------------------------------------------------------- main */

int daemon_main(int v)
{
    static const int sigs[2] = { SIGTERM, SIGINT };
    char path[1024];
    int i;
    CFRunLoopSourceContext ctx = { 0 };
    IOHIDManagerRef mgr;
    const void *keys[3], *vals[3];
    CFDictionaryRef match;

    verbose = v;
    mkdir(ml_dir(), 0700);
    snprintf(path, sizeof path, "%s/lock", ml_dir());
    if (open(path, O_RDWR | O_CREAT | O_EXLOCK | O_NONBLOCK | O_CLOEXEC, 0600) < 0)
        return 0;                   /* another daemon holds the lock */
    pid = getpid();

    rl = CFRunLoopGetMain();
    CFRunLoopAddCommonMode(rl, RPC);
    ctx.perform = work;
    work_src = CFRunLoopSourceCreate(0, 0, &ctx);
    CFRunLoopAddSource(rl, work_src, kCFRunLoopDefaultMode);

    CFNotificationCenterAddObserver(CFNotificationCenterGetDarwinNotifyCenter(), 0, reload_cb,
                                    CFSTR(ML_NOTE_RELOAD), 0, CFNotificationSuspensionBehaviorDeliverImmediately);

    for (i = 0; i < 2; i++) {
        dispatch_source_t s;
        signal(sigs[i], SIG_IGN);
        s = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, sigs[i], 0, dispatch_get_main_queue());
        dispatch_source_set_event_handler_f(s, sig_cb);
        dispatch_resume(s);
    }

    mgr = IOHIDManagerCreate(0, kIOHIDOptionsTypeNone);
    keys[0] = CFSTR(kIOHIDVendorIDKey);       vals[0] = num(0x046D);
    keys[1] = CFSTR(kIOHIDDeviceUsagePageKey); vals[1] = num(0xFF43);
    keys[2] = CFSTR(kIOHIDDeviceUsageKey);     vals[2] = num(0x0202);
    match = CFDictionaryCreate(0, keys, vals, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    IOHIDManagerSetDeviceMatching(mgr, match);
    IOHIDManagerRegisterDeviceMatchingCallback(mgr, matched, 0);
    IOHIDManagerRegisterDeviceRemovalCallback(mgr, removed, 0);
    IOHIDManagerScheduleWithRunLoop(mgr, rl, kCFRunLoopDefaultMode);
    IOHIDManagerOpen(mgr, kIOHIDOptionsTypeNone);   /* kIOReturnNotPermitted is not fatal */

    refresh_perms();
    post(0, G_STATUS);              /* initial global status, written by the first work() run */
    CFRunLoopRun();
    return 0;
}
