/* daemon.c - IOHID device handling, HID++ 2.0, apply config, events (DESIGN.md sections 3, 5, 6, 11).
   One thread. Nothing is polled: the process sleeps in CFRunLoopRun until a HID++ report, a
   device match/removal, a reload notification or a signal arrives. Up to ML_MAX_DEVICES mice,
   each in its own struct mouse; still only one HID++ call in flight, made only from work(). */
#include "mouselet.h"
#include <CoreFoundation/CoreFoundation.h>   /* also brings signal, stddef, stdio, stdlib, string */
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#define SWID 0x0B
#define RPC  CFSTR("MLRPC")
#define FOR_MICE(m) for (m = mice; m < mice + ML_MAX_DEVICES; m++)
#define IDX(m) ((int)((m) - mice))
#define LOG(...) do { if (verbose) fprintf(stderr, __VA_ARGS__); } while (0)
#define P(...) ((const uint8_t[6]){ __VA_ARGS__ })   /* HID++ parameter bytes, zero-padded */

/* Per-mouse pending bits, handled by work() lowest first (RELOAD and APPLY together). */
enum { P_SETUP = 1, P_RELOAD = 2, P_APPLY = 4, P_TOGGLE = 8, P_STATUS = 16 };
/* Global pending bits: EXIT first; G_STATUS rewrites the global status file. */
enum { G_EXIT = 1, G_RELOAD = 2, G_STATUS = 4 };
/* Feature slots: f[] holds the index (0 = absent), fid[] the feature id found. */
enum { REPROG, DPI, WHEEL, WDS, BATT, SS, NFEAT };

/* An action without its label (the daemon never needs it); actions.c has the same struct. */
typedef struct { uint8_t type; uint16_t arg; uint32_t mods; } act;
extern void ml_action_run(const act *a);
extern void ml_hscroll(int on);

struct mouse {
    IOHIDDeviceRef dev;             /* retained; 0 = free slot */
    IOHIDQueueRef queue;
    IOHIDElementRef el_data, el_trig;
    ml_status st;                   /* device part (name .. buttons) of status-<id> */
    act btn[ML_MAX_BUTTONS];        /* effective action of st.buttons[k] (section 5.5 fallbacks applied) */
    act gest[ML_G_COUNT];
    int gx, gy;
    unsigned seq;                   /* match order, for `devices` */
    uint16_t dpi_list[8];           /* discrete DPI list when no step */
    uint8_t last[20];               /* last 0x11 report, r[0] = 0x11 */
    uint16_t held[4], g_cid, hs_cid, fid[NFEAT];   /* held .. raw_ok: cleared together by clear_features() */
    uint8_t f[NFEAT], dpi_n;
    uint8_t clicks;                 /* bit c - 0x50: control c exists (click: targets 0x50..0x56) */
    uint8_t raw_ok;                 /* bit k: st.buttons[k] supports rawXY */
    uint8_t pend, open, ready, g_fired;   /* outside setup(), open == ready */
    char id[ML_ID_LEN];
};

static int verbose, pid, perm_in, perm_post;
static unsigned seqno;
static uint8_t gpend, rbuf[64];     /* rbuf: fallback report-callback buffer; callbacks run one at a time */
static CFRunLoopRef rl;
static CFRunLoopSourceRef work_src;
static struct mouse mice[ML_MAX_DEVICES];
/* While a call waits, rpc_m is the mouse asked; rpc_got: 0 none, 1 reply, 2 error reply (in R). */
static struct mouse *rpc_m;
static int rpc_got;
static uint8_t want_f, want_fn, R[20];

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int has(const uint16_t *s, uint16_t c) {
    return s[0] == c || s[1] == c || s[2] == c || s[3] == c;
}

static void hexlog(struct mouse *m, const char *tag, const uint8_t *r) {
    int i;
    LOG("%d%s", IDX(m), tag);
    for (i = 0; i < 20; i++) LOG(" %02x", r[i]);
    LOG("\n");
}

/* m == 0: global bits. */
static void post(struct mouse *m, uint8_t bits) {
    *(m ? &m->pend : &gpend) |= bits;
    CFRunLoopSourceSignal(work_src);
    CFRunLoopWakeUp(rl);
}

static void set_ready(struct mouse *m, int v) {
    if (m->ready != v) post(0, G_STATUS);
    m->ready = v;
}

/* ml_action_run ignores DEFAULT, NONE, CLICK and GESTURE. */
static void run_act(struct mouse *m, const act *a) {
    if (a->type == ML_ACT_WHEEL_TOGGLE)
        post(m, P_TOGGLE);
    else
        ml_action_run(a);
}

/* Ends a held horizontal scroll (release, reassignment, disconnect). */
static void hs_stop(struct mouse *m) {
    if (!m->hs_cid) return;
    m->hs_cid = 0;
    ml_hscroll(0);
}

/* Up to 4 diverted controls held: a press runs its action or starts a gesture, the release ends it. */
static void ev_buttons(struct mouse *m, const uint8_t *r) {
    uint16_t now[4];
    int i, k;
    for (i = 0; i < 4; i++) now[i] = (uint16_t)(r[4 + 2 * i] << 8 | r[5 + 2 * i]);
    for (i = 0; i < 4; i++) {
        for (k = 0; k < m->st.nbuttons && m->st.buttons[k] != now[i]; k++) ;
        if (!now[i] || has(m->held, now[i]) || k == m->st.nbuttons) continue;
        if (m->btn[k].type == ML_ACT_HSCROLL) {
            m->hs_cid = now[i];
            ml_hscroll(1);
        } else if (m->btn[k].type != ML_ACT_GESTURE)
            run_act(m, &m->btn[k]);
        else if (!m->g_cid) {
            m->g_cid = now[i];
            m->gx = m->gy = m->g_fired = 0;
        }
    }
    if (m->g_cid && has(m->held, m->g_cid) && !has(now, m->g_cid)) {
        if (!m->g_fired) run_act(m, &m->gest[ML_G_TAP]);
        m->g_cid = 0;
    }
    if (m->hs_cid && !has(now, m->hs_cid)) hs_stop(m);
    memcpy(m->held, now, sizeof now);
}

static void ev_rawxy(struct mouse *m, const uint8_t *r) {
    int thr = m->st.dpi / 4 > 100 ? m->st.dpi / 4 : 100, ax, ay;
    if (!m->g_cid || m->g_fired) return;
    m->gx += (int16_t)(r[4] << 8 | r[5]);
    m->gy += (int16_t)(r[6] << 8 | r[7]);
    ax = abs(m->gx);
    ay = abs(m->gy);
    if (ax < thr && ay < thr) return;
    m->g_fired = 1;
    run_act(m, &m->gest[ax >= ay ? (m->gx < 0 ? ML_G_LEFT : ML_G_RIGHT)
                                 : m->gy < 0 ? ML_G_UP : ML_G_DOWN]);
}

static void ev_battery(struct mouse *m, const uint8_t *r) {
    m->st.battery = r[4] <= 100 ? r[4] : -1;
    m->st.charging = r[6] >= 1 && r[6] <= (m->fid[BATT] == 0x1004 ? 3 : 4);
}

static void on_report(struct mouse *m, const uint8_t *r) {
    uint8_t f = r[2], ev = r[3] >> 4;
    if (r[0] != 0x11 || r[1] != 0xFF) return;
    if (m == rpc_m && !rpc_got &&
        ((f == want_f && r[3] == want_fn) || (f == 0xFF && r[3] == want_f && r[4] == want_fn))) {
        memcpy(R, r, 20);
        rpc_got = f == 0xFF ? 2 : 1;
        hexlog(m, "<-", r);
        CFRunLoopStop(rl);
        return;
    }
    if (f == 0xFF || (r[3] & 0x0F)) return;   /* error reply, another program's reply, or not ours */
    hexlog(m, "ev", r);
    if (!f) return;
    if (f == m->f[REPROG] && ev == 0)
        ev_buttons(m, r);
    else if (f == m->f[REPROG] && ev == 1)
        ev_rawxy(m, r);
    else if (f == m->f[BATT] && ev == 0) {
        ev_battery(m, r);
        post(m, P_STATUS);
    } else if (f == m->f[WDS] && ev == 0)
        post(m, P_APPLY);
}

static void queue_cb(void *ctx, IOReturn res, void *sender) {
    struct mouse *m = ctx;
    IOHIDValueRef v;
    while ((v = IOHIDQueueCopyNextValueWithTimeout(m->queue, 0))) {
        IOHIDElementRef e = IOHIDValueGetElement(v);
        if (e == m->el_data && IOHIDValueGetLength(v) >= 19)
            memcpy(m->last + 1, IOHIDValueGetBytePtr(v), 19);
        if (e == m->el_trig) on_report(m, m->last);
        CFRelease(v);
    }
}

static void report_cb(void *ctx, IOReturn res, void *sender, IOHIDReportType t, uint32_t id, uint8_t *rep,
                      CFIndex len) {
    if (id == 0x11 && len >= 20) on_report(ctx, rep);
}

static void clear_features(struct mouse *m) {
    hs_stop(m);
    memset(m->held, 0, offsetof(struct mouse, pend) - offsetof(struct mouse, held));
}

static void dev_close(struct mouse *m) {
    if (m->queue) {
        IOHIDQueueStop(m->queue);
        IOHIDQueueUnscheduleFromRunLoop(m->queue, rl, kCFRunLoopCommonModes);
        CFRelease(m->queue);
    } else if (m->open) {
        IOHIDDeviceRegisterInputReportCallback(m->dev, rbuf, sizeof rbuf, 0, 0);
        IOHIDDeviceUnscheduleFromRunLoop(m->dev, rl, kCFRunLoopCommonModes);
    }
    if (m->open) IOHIDDeviceClose(m->dev, kIOHIDOptionsTypeNone);
    m->open = 0;
    m->queue = 0;
    m->el_data = m->el_trig = 0;
    clear_features(m);
    set_ready(m, 0);
    post(m, P_STATUS);
}

/* Prefer a queue on the 19-byte vendor data element and the report's trigger element (no wakeups for
   pointer movement), its cache primed with the current value. Else fall back to a report callback. */
static void start_input(struct mouse *m) {
    CFArrayRef els = IOHIDDeviceCopyMatchingElements(m->dev, 0, kIOHIDOptionsTypeNone);
    IOHIDValueRef v = 0;
    CFIndex i;
    for (i = 0; els && i < CFArrayGetCount(els); i++) {
        IOHIDElementRef e = (IOHIDElementRef)CFArrayGetValueAtIndex(els, i);
        IOHIDElementType t;
        if (IOHIDElementGetReportID(e) != 0x11) continue;
        t = IOHIDElementGetType(e);
        if (t == kIOHIDElementTypeInput_NULL && IOHIDElementGetUsage(e) == 0xFFFFFFFF)
            m->el_trig = e;
        else if (!m->el_data && t >= kIOHIDElementTypeInput_Misc && t <= kIOHIDElementTypeInput_ScanCodes &&
                 IOHIDElementGetUsagePage(e) == 0xFF43 && IOHIDElementGetReportSize(e) == 8 &&
                 IOHIDElementGetReportCount(e) == 19)
            m->el_data = e;
    }
    if (els) CFRelease(els);        /* the device keeps its elements alive */
    m->last[0] = 0x11;
    if (m->el_data && m->el_trig) {
        if (IOHIDDeviceGetValue(m->dev, m->el_data, &v) == kIOReturnSuccess && v &&
            IOHIDValueGetLength(v) >= 19)
            memcpy(m->last + 1, IOHIDValueGetBytePtr(v), 19);
        m->queue = IOHIDQueueCreate(0, m->dev, 16, kIOHIDOptionsTypeNone);
    }
    if (m->queue) {
        IOHIDQueueAddElement(m->queue, m->el_data);
        IOHIDQueueAddElement(m->queue, m->el_trig);
        IOHIDQueueRegisterValueAvailableCallback(m->queue, queue_cb, m);
        IOHIDQueueScheduleWithRunLoop(m->queue, rl, kCFRunLoopCommonModes);
        IOHIDQueueStart(m->queue);
    } else {
        m->el_data = m->el_trig = 0;
        IOHIDDeviceRegisterInputReportCallback(m->dev, rbuf, sizeof rbuf, report_cb, m);
        IOHIDDeviceScheduleWithRunLoop(m->dev, rl, kCFRunLoopCommonModes);
    }
}

/* Run the private mode for up to secs while m is open, until a reply from ask (if any) arrives. */
static void wait_rpc(struct mouse *m, struct mouse *ask, double secs) {
    CFAbsoluteTime end = CFAbsoluteTimeGetCurrent() + secs;
    double rem;
    rpc_m = ask;
    rpc_got = 0;
    while (!rpc_got && m->open && (rem = end - CFAbsoluteTimeGetCurrent()) > 0)
        if (CFRunLoopRunInMode(RPC, rem, false) == kCFRunLoopRunFinished) break;
    rpc_m = 0;
}

/* Section 5.2. Returns 1 with the reply in R; 0 if gone, timed out twice or answered with an error
   (busy is retried 3 times after 50 ms). Other mice's events meanwhile set their own pending bits. */
static int call(struct mouse *m, uint8_t feat, uint8_t fn, const uint8_t *p) {
    uint8_t o[20] = { 0x11, 0xFF, feat, (uint8_t)(fn << 4 | SWID) };
    int tries = 0, busy = 0;
    if (p) memcpy(o + 4, p, 6);
    while (m->open && tries < 2) {
        want_f = feat;
        want_fn = o[3];
        hexlog(m, "->", o);
        if (IOHIDDeviceSetReport(m->dev, kIOHIDReportTypeOutput, 0x11, o, 20) != kIOReturnSuccess)
            dev_close(m);
        wait_rpc(m, m, 1.0);        /* returns at once if closed */
        if (rpc_got == 1) return 1;
        if (rpc_got == 2 && (R[5] != 8 || busy++ >= 3)) return 0;
        tries += !rpc_got;
        if (rpc_got) wait_rpc(m, 0, 0.05);
    }
    return 0;
}

/* A request to the feature in slot s, if the mouse has it. */
static int rq(struct mouse *m, int s, uint8_t fn, const uint8_t *p) {
    return m->f[s] && call(m, m->f[s], fn, p);
}

static void divert(struct mouse *m, uint16_t c, uint8_t flags, uint16_t to) {
    rq(m, REPROG, 3, P(c >> 8, c, flags, to >> 8, to));
}

static void read_ss(struct mouse *m) {
    ml_status *st = &m->st;
    if (!rq(m, SS, st->ss_feature == 0x2111, 0)) return;
    st->wheel_mode = R[4] == 1 ? ML_WHEEL_FREE : R[5] == 0xFF ? ML_WHEEL_RATCHET : ML_WHEEL_SMART;
    st->ss_threshold = clamp(R[5], 1, 50);
    st->wheel_torque = st->torque_cap ? clamp(R[6], 1, 100) : 0;
}

/* Load this mouse's config (falling back to the global template, section 11.2), apply it, read back. */
static void apply(struct mouse *m) {
    static const ml_action dflt;
    ml_status *st = &m->st;
    ml_config cfg;
    int k, i, t = 0, w, v2 = st->ss_feature == 0x2111;
    if (ml_config_load(m->id, &cfg) < 0) ml_config_load(NULL, &cfg);
    if (cfg.dpi && st->dpi_max) {   /* snap to the step, or to the nearest listed value */
        int v = clamp(cfg.dpi, st->dpi_min, st->dpi_max);
        for (i = k = 0; i < m->dpi_n; i++)
            if (abs(m->dpi_list[i] - v) < abs(m->dpi_list[k] - v)) k = i;
        v = st->dpi_step ? st->dpi_min + (v - st->dpi_min + st->dpi_step / 2) / st->dpi_step * st->dpi_step
                         : m->dpi_list[k];
        rq(m, DPI, 3, P(0, v >> 8, v));
    }
    if (v2 && st->torque_cap && cfg.wheel_torque >= 1 && cfg.wheel_torque <= 100) t = cfg.wheel_torque;
    if ((w = cfg.wheel_mode) != ML_WHEEL_KEEP || t)
        rq(m, SS, v2 + 1, P(w == ML_WHEEL_KEEP ? 0 : w == ML_WHEEL_FREE ? 1 : 2,
                            w == ML_WHEEL_KEEP || w == ML_WHEEL_FREE ? 0 : w == ML_WHEEL_RATCHET ? 0xFF
                            : cfg.ss_threshold, t));
    if (cfg.wheel_invert != -1 && st->invert_cap) rq(m, WHEEL, 2, P(cfg.wheel_invert ? 0x04 : 0x00));
    for (k = 0; k < st->nbuttons; k++) {
        uint16_t c = st->buttons[k];
        const ml_action *a = &dflt;
        for (i = 0; i < cfg.nbuttons; i++)
            if (cfg.buttons[i].cid == c) a = &cfg.buttons[i].act;
        if ((a->type == ML_ACT_CLICK && !((unsigned)a->arg - 0x50 < 8 && m->clicks >> (a->arg - 0x50) & 1)) ||
            (a->type == ML_ACT_GESTURE && !(m->raw_ok >> k & 1)))
            a = &dflt;
        m->btn[k] = (act){ a->type, a->arg, a->mods };
        t = a->type;
        divert(m, c, t == ML_ACT_GESTURE ? 0x33 : t == ML_ACT_DEFAULT || t == ML_ACT_CLICK ? 0x22 : 0x23,
               t == ML_ACT_CLICK ? a->arg : c);
    }
    for (i = 0; i < ML_G_COUNT; i++)
        m->gest[i] = (act){ cfg.gesture[i].type, cfg.gesture[i].arg, cfg.gesture[i].mods };
    m->g_cid = 0;                   /* the held gesture button may have been reassigned */
    hs_stop(m);
    if (rq(m, DPI, 2, 0)) {
        st->dpi = R[5] << 8 | R[6];
        st->dpi_default = R[7] << 8 | R[8];
    }
    read_ss(m);
    if (rq(m, WHEEL, 1, 0)) st->wheel_invert = (R[4] & 0x04) != 0;
    if (rq(m, BATT, m->fid[BATT] == 0x1004, 0)) ev_battery(m, R);
    m->pend |= P_STATUS;
}

static void refresh_perms(void) {
    int a = IOHIDCheckAccess(kIOHIDRequestTypeListenEvent) == kIOHIDAccessTypeGranted;
    int b = IOHIDCheckAccess(kIOHIDRequestTypePostEvent) == kIOHIDAccessTypeGranted;
    if (a != perm_in || b != perm_post) post(0, G_STATUS);
    perm_in = a;
    perm_post = b;
}

/* 1 if v is a CFString that fits in buf. */
static int cstr(CFTypeRef v, char *buf, CFIndex cap) {
    return v && CFGetTypeID(v) == CFStringGetTypeID() &&
           CFStringGetCString((CFStringRef)v, buf, cap, kCFStringEncodingUTF8);
}

/* Open (never open here, see struct mouse), find the features, read the capabilities, apply. */
static void setup(struct mouse *m) {
    /* Looked up in this order; the second of a pair only if the first is absent. */
    static const uint16_t ids[8] = { 0x1B04, 0x2201, 0x2121, 0x1D4B, 0x1004, 0x1000, 0x2111, 0x2110 };
    static const uint8_t slot[8] = { REPROG, DPI, WHEEL, WDS, BATT, BATT, SS, SS };
    ml_status *st = &m->st;
    IOReturn r = IOHIDDeviceOpen(m->dev, kIOHIDOptionsTypeNone);
    int i, n, w;
    LOG("%d %s IOHIDDeviceOpen = 0x%x\n", IDX(m), m->id, r);
    refresh_perms();
    if (r != kIOReturnSuccess) {
        post(m, P_STATUS);
        return;
    }
    m->open = 1;
    start_input(m);
    clear_features(m);
    memset(st, 0, sizeof *st);
    st->battery = -1;
    for (i = 0; i < 8; i++) {
        uint8_t s = slot[i], idx;
        if (m->f[s]) continue;
        idx = call(m, 0, 0, P(ids[i] >> 8, ids[i])) ? R[4] : 0;
        LOG("%d feature %04x -> idx 0x%02x\n", IDX(m), ids[i], idx);
        if ((m->f[s] = idx)) m->fid[s] = ids[i];
        if (!i && !m->open) return; /* lost during the first request */
    }
    st->ss_feature = m->fid[SS];
    if (rq(m, DPI, 1, 0))
        for (i = 5; i + 1 < 20 && (w = R[i] << 8 | R[i + 1]); i += 2) {
            if (w >= 0xE000) {
                st->dpi_step = w - 0xE000;
                continue;
            }
            if (!st->dpi_min || w < st->dpi_min) st->dpi_min = w;
            if (w > st->dpi_max) st->dpi_max = w;
            m->dpi_list[m->dpi_n++] = (uint16_t)w;   /* at most 7 in a reply */
        }
    if (st->ss_feature == 0x2111 && rq(m, SS, 0, 0)) st->torque_cap = R[4] & 1;
    if (rq(m, WHEEL, 0, 0)) st->invert_cap = (R[5] & 0x08) != 0;
    if (rq(m, REPROG, 0, 0))
        for (i = 0, n = R[4]; i < n; i++) {
            unsigned cid;
            if (!rq(m, REPROG, 1, P(i))) continue;
            cid = R[4] << 8 | R[5];
            if (cid - 0x50 < 8) m->clicks |= 1 << (cid - 0x50);
            if ((R[8] & 0x30) == 0x30 && !(R[8] & 0x80) && st->nbuttons < ML_MAX_BUTTONS) {
                m->raw_ok |= (R[12] & 1) << st->nbuttons;
                st->buttons[st->nbuttons++] = (uint16_t)cid;
            }
        }
    apply(m);
    cstr(IOHIDDeviceGetProperty(m->dev, CFSTR(kIOHIDProductKey)), st->name, sizeof st->name);
    set_ready(m, m->open);
    post(m, P_STATUS);
}

static void wheel_toggle(struct mouse *m) {
    int v2 = m->st.ss_feature == 0x2111;
    if (!rq(m, SS, v2, 0)) return;
    rq(m, SS, v2 + 1, P(R[4] == 2 ? 1 : 2));
    read_ss(m);
    post(m, P_STATUS);
}

/* m: write status-<id>, or unlink it if m is not set up. m == 0: write the global status. */
static void save(struct mouse *m) {
    ml_status s = m ? m->st : (ml_status){ 0 };
    struct mouse *x, *y;
    char path[1024];
    s.pid = pid;
    s.perm_input = perm_in;
    s.perm_post = perm_post;
    s.connected = m != 0;
    FOR_MICE(x) if (!m && x->ready) {   /* devices, in match order */
        int rank = 0;
        FOR_MICE(y) rank += y->ready && y->seq < x->seq;
        memcpy(s.devices[rank], x->id, ML_ID_LEN);
        s.ndevices++;
    }
    snprintf(path, sizeof path, "%s/status-%s", ml_dir(), m ? m->id : "");
    if (m && !m->ready)
        unlink(path);
    else
        ml_status_save(m ? m->id : NULL, &s);
}

static void do_exit(void) {
    struct mouse *m;
    int k;
    FOR_MICE(m) {
        for (k = 0; k < m->st.nbuttons; k++) divert(m, m->st.buttons[k], 0x22, m->st.buttons[k]);
        m->ready = 0;
        if (m->dev) save(m);
    }
    pid = 0;
    refresh_perms();
    save(0);
    ml_notify(ML_NOTE_STATUS);
    exit(0);
}

/* One step at a time, so EXIT is seen between any two steps; mice in slot order, then global status. */
static void work(void *info) {
    struct mouse *m;
    int note = 0;
    for (;;) {
        unsigned p, b;
        if (gpend & G_EXIT) do_exit();
        if (gpend & G_RELOAD) {
            gpend &= ~G_RELOAD;
            refresh_perms();
            FOR_MICE(m) if (m->dev) m->pend |= P_RELOAD;
        }
        FOR_MICE(m) if (m->pend) break;
        if (m == mice + ML_MAX_DEVICES) {
            if (!(gpend & G_STATUS)) break;
            gpend &= ~G_STATUS;
            m = 0;
        }
        p = m ? m->pend : P_STATUS;
        b = p & -p;
        if (b & (P_RELOAD | P_APPLY)) b = P_RELOAD | P_APPLY;
        if (m) m->pend &= ~b;
        if (b == P_SETUP || (b & P_RELOAD && !m->ready && p & P_RELOAD))
            setup(m);               /* a reload retries a mouse that is not set up */
        else if (b & P_RELOAD && m->ready)
            apply(m);
        else if (b == P_TOGGLE)
            wheel_toggle(m);
        else if (b == P_STATUS) {
            save(m);
            note = 1;
        }
    }
    if (note) ml_notify(ML_NOTE_STATUS);
}

static long long prop(IOHIDDeviceRef d, CFStringRef key) {
    long long v = 0;
    CFTypeRef n = IOHIDDeviceGetProperty(d, key);
    if (n && CFGetTypeID(n) == CFNumberGetTypeID())
        CFNumberGetValue((CFNumberRef)n, kCFNumberLongLongType, &v);
    return v;
}

/* Section 11.1: <ProductID 4 hex>-<SerialNumber lower-cased, [0-9a-z] only>, or LocationID if empty. */
static void make_id(IOHIDDeviceRef d, char *id) {
    char s[128], *p;
    int n = snprintf(id, ML_ID_LEN, "%04x-", (unsigned)prop(d, CFSTR(kIOHIDProductIDKey)) & 0xFFFF);
    if (!cstr(IOHIDDeviceGetProperty(d, CFSTR(kIOHIDSerialNumberKey)), s, sizeof s)) s[0] = 0;
    for (p = s; *p && n < ML_ID_LEN - 1; p++)
        if ((unsigned)(*p - '0') < 10 || (unsigned)((*p | 0x20) - 'a') < 26)
            id[n++] = *p | 0x20;    /* digits already have bit 5 set */
    id[n] = 0;
    if (n == 5) snprintf(id + 5, ML_ID_LEN - 5, "%08x", (unsigned)prop(d, CFSTR(kIOHIDLocationIDKey)));
}

static void matched(void *ctx, IOReturn res, void *sender, IOHIDDeviceRef d) {
    struct mouse *m, *f = 0;
    char id[ML_ID_LEN];
    if (prop(d, CFSTR(kIOHIDPrimaryUsagePageKey)) != 1 || prop(d, CFSTR(kIOHIDPrimaryUsageKey)) != 2) return;
    make_id(d, id);
    FOR_MICE(m) {
        if (m->dev && !strcmp(m->id, id)) return;   /* same id already open */
        if (!m->dev && !f) f = m;
    }
    LOG("match %s\n", id);
    if (!f) return;                 /* ML_MAX_DEVICES already open */
    f->dev = (IOHIDDeviceRef)CFRetain(d);
    memcpy(f->id, id, ML_ID_LEN);
    f->seq = ++seqno;
    post(f, P_SETUP);
}

/* Nothing to undo on a device that is gone: free the slot. Never runs during a call (default mode). */
static void removed(void *ctx, IOReturn res, void *sender, IOHIDDeviceRef d) {
    struct mouse *m;
    FOR_MICE(m) if (m->dev == d) {
        dev_close(m);
        save(m);                    /* not ready now: unlinks status-<id> */
        CFRelease(d);
        memset(m, 0, sizeof *m);
    }
}

static void reload_cb(CFNotificationCenterRef c, void *o, CFStringRef n, const void *obj, CFDictionaryRef i) {
    post(0, G_RELOAD);
}

static void sig_cb(void *ctx) { post(0, G_EXIT); }

int daemon_main(int v) {
    static const int sigs[2] = { SIGTERM, SIGINT }, match[3] = { 0x046D, 0xFF43, 0x0202 };
    const void *vals[3], *keys[3] = { CFSTR(kIOHIDVendorIDKey), CFSTR(kIOHIDDeviceUsagePageKey),
                                      CFSTR(kIOHIDDeviceUsageKey) };
    char path[1024];
    int i;
    CFRunLoopSourceContext ctx = { .perform = work };
    IOHIDManagerRef mgr;
    verbose = v;
    mkdir(ml_dir(), 0700);
    snprintf(path, sizeof path, "%s/lock", ml_dir());
    if (open(path, O_RDWR | O_CREAT | O_EXLOCK | O_NONBLOCK | O_CLOEXEC, 0600) < 0)
        return 0;                   /* another daemon holds the lock */
    pid = getpid();
    rl = CFRunLoopGetMain();
    CFRunLoopAddCommonMode(rl, RPC);
    work_src = CFRunLoopSourceCreate(0, 0, &ctx);
    CFRunLoopAddSource(rl, work_src, kCFRunLoopDefaultMode);
    CFNotificationCenterAddObserver(CFNotificationCenterGetDarwinNotifyCenter(), 0, reload_cb,
                                    CFSTR(ML_NOTE_RELOAD), 0,
                                    CFNotificationSuspensionBehaviorDeliverImmediately);
    for (i = 0; i < 2; i++) {
        dispatch_source_t s;
        signal(sigs[i], SIG_IGN);
        s = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, sigs[i], 0, dispatch_get_main_queue());
        dispatch_source_set_event_handler_f(s, sig_cb);
        dispatch_resume(s);
    }
    mgr = IOHIDManagerCreate(0, kIOHIDOptionsTypeNone);
    for (i = 0; i < 3; i++) vals[i] = CFNumberCreate(0, kCFNumberIntType, &match[i]);
    IOHIDManagerSetDeviceMatching(mgr, CFDictionaryCreate(0, keys, vals, 3, &kCFTypeDictionaryKeyCallBacks,
                                                          &kCFTypeDictionaryValueCallBacks));
    IOHIDManagerRegisterDeviceMatchingCallback(mgr, matched, 0);
    IOHIDManagerRegisterDeviceRemovalCallback(mgr, removed, 0);
    IOHIDManagerScheduleWithRunLoop(mgr, rl, kCFRunLoopDefaultMode);
    IOHIDManagerOpen(mgr, kIOHIDOptionsTypeNone);   /* kIOReturnNotPermitted is not fatal */
    refresh_perms();
    post(0, G_STATUS);              /* initial global status, written by the first work() run */
    CFRunLoopRun();
    return 0;
}
