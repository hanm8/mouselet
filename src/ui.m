/* ui.m - settings window (WP-B, DESIGN.md section 7) and menu bar icon (`--menubar`, section 12).
   AppKit is never linked: it is dlopen()ed in app_main and every class is looked up at run time
   with objc_getClass. The header is imported for declarations only.
   Views are held __unsafe_unretained: their superview owns them. */
#import <AppKit/AppKit.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <objc/runtime.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "mouselet.h"

#define C(n) ((Class)objc_getClass(#n))
#ifndef ML_LAUNCHCTL                 /* test builds may point this at a fake */
#define ML_LAUNCHCTL "/bin/launchctl"
#endif
#define NG 8                         /* index of the first gesture popup in P[] / L[] / Act[] */
#define NP (NG + ML_G_COUNT)
#define MODS (ML_MOD_SHIFT | ML_MOD_CTRL | ML_MOD_ALT | ML_MOD_CMD | ML_MOD_FN)
#define U __unsafe_unretained

extern char **environ;

@interface MXUI : NSObject @end

/* Fixed views, created from table VT in this order. */
enum { V_NAME, V_BATT, V_PL0, V_PB0, V_PL1, V_PB1, V_H0, V_LDPI, V_SDPI, V_VDPI, V_H1, V_LWHEEL,
       V_PWHEEL, V_LSS, V_SSS, V_VSS, V_LTQ, V_STQ, V_VTQ, V_INV, V_H2, V_H3, V_AUTO, V_BAR, V_RESTORE,
       V_DEV, NV };
enum { K_LABEL, K_HEAD, K_WRAP, K_BUTTON, K_SLIDER, K_POPUP, K_CHECK };
enum { A_NONE, A_SLIDE, A_SAVE, A_PICK, A_GRANT, A_AUTO, A_RESTORE, A_DEV, A_OPEN };  /* tag = act << 5 | index */
static const struct { uint8_t kind, act, tag; const char *text; } VT[NV] = {
    { K_HEAD, 0, 0, "" }, { K_LABEL, 0, 0, "" },
    { K_WRAP, 0, 0, "Input Monitoring is required to talk to the mouse." },
    { K_BUTTON, A_GRANT, 0, "Grant\xE2\x80\xA6" },
    { K_WRAP, 0, 0, "Accessibility is required for keystroke and desktop actions." },
    { K_BUTTON, A_GRANT, 1, "Grant\xE2\x80\xA6" },
    { K_HEAD, 0, 0, "Pointer" }, { K_LABEL, 0, 0, "Pointer speed (DPI)" }, { K_SLIDER, A_SLIDE, V_SDPI, 0 },
    { K_LABEL, 0, 0, "" },
    { K_HEAD, 0, 0, "Wheel" }, { K_LABEL, 0, 0, "Scroll wheel" }, { K_POPUP, A_SAVE, 0, 0 },
    { K_LABEL, 0, 0, "SmartShift sensitivity" }, { K_SLIDER, A_SLIDE, V_SSS, 0 }, { K_LABEL, 0, 0, "" },
    { K_LABEL, 0, 0, "Ratchet force" }, { K_SLIDER, A_SLIDE, V_STQ, 0 }, { K_LABEL, 0, 0, "" },
    { K_CHECK, A_SAVE, 0, "Reverse scroll direction (this mouse only)" },
    { K_HEAD, 0, 0, "Buttons" }, { K_HEAD, 0, 0, "Gestures" },
    { K_CHECK, A_AUTO, 0, "Run in the background at login" },   /* tag = agent: 0 daemon, 1 menu bar */
    { K_CHECK, A_AUTO, 1, "Show in menu bar" },
    { K_BUTTON, A_RESTORE, 0, "Restore Defaults" },
    { K_POPUP, A_DEV, 0, 0 },                     /* mouse picker, replaces V_NAME with >= 2 mice */
};

static MXUI *D;
static NSWindow *W;
static NSAlert *Alert;                   /* the recording sheet while it is up */
static id Mon;
static U id Tick;
static U id V[NV], P[NP], L[NP];
static ml_action Act[NP];                /* committed action of each popup */
static uint16_t Cid[ML_MAX_BUTTONS];
static int NB, RecIdx, Recorded, ShowPerm[2];
static ml_config Cfg;                    /* selected mouse's config (template if it has none) */
static ml_status St, G;                  /* selected mouse's status; global status */
static char Sel[ML_ID_LEN];              /* selected mouse id, "" if none (section 11.5) */
static int Loaded, Conn;
static CGFloat Top, Hgt;
static char Exe[PATH_MAX], Plist[PATH_MAX], Dom[24], Svc[2][48];
static const char *Home;
static id Bar;                           /* the status item; non-nil only in --menubar mode */
static pid_t Kid;                        /* --menubar: last settings process spawned */

/* ---------- small helpers ---------- */

static NSString *S(const char *s) { return [C(NSString) stringWithUTF8String:s]; }

static id mk(int kind, int act, int tag, const char *text, U NSView *parent)
{
    NSString *s = text ? S(text) : nil;
    SEL a = @selector(act:);
    id v;
    tag |= act << 5;
    switch (kind) {
    case K_WRAP:
        v = [C(NSTextField) wrappingLabelWithString:s];
        [v setPreferredMaxLayoutWidth:300];
        break;
    case K_BUTTON: v = [C(NSButton) buttonWithTitle:s target:D action:a]; break;
    case K_CHECK:  v = [C(NSButton) checkboxWithTitle:s target:D action:a]; break;
    case K_SLIDER:
        v = [C(NSSlider) sliderWithValue:1 minValue:1 maxValue:100 target:D action:a];
        [v setContinuous:NO];
        break;
    case K_POPUP:
        v = [[C(NSPopUpButton) alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO];
        [v setTarget:D];
        [v setAction:a];
        break;
    default:
        v = [C(NSTextField) labelWithString:s];
        if (kind == K_HEAD) [v setFont:[C(NSFont) boldSystemFontOfSize:13]];
    }
    [v setTag:tag];
    [parent addSubview:v];
    return v;
}

static void item(U id p, const char *title, int tag)
{
    [p addItemWithTitle:S(title)];
    [[p lastItem] setTag:tag];
}

/* A status menu item (section 12.2); tag 0 = no action, so the menu disables it. With no target
   the action goes up the responder chain to the application delegate. */
static void mi(U NSMenu *m, const char *t, int tag)
{
    [[m addItemWithTitle:S(t) action:tag ? @selector(act:) : NULL keyEquivalent:@""] setTag:tag];
}

static int on(int v) { return [V[v] state] == NSControlStateValueOn; }
static void set_on(int v, int b) { [V[v] setState:b ? NSControlStateValueOn : NSControlStateValueOff]; }
static int ival(int v) { return [V[v] intValue]; }

/* Enable a control and dim its labels with it. */
static void en(U id c, U id l, U id v, int e)
{
    [c setEnabled:e];
    [l setAlphaValue:e ? 1 : 0.4];
    [v setAlphaValue:e ? 1 : 0.4];
}

/* ---------- launchd ---------- */

static int running(void) { return G.pid > 0 && kill(G.pid, 0) == 0; }

static void lctl(const char *a, const char *b, const char *c)
{
    char *argv[] = { "launchctl", (char *)a, (char *)b, (char *)c, NULL };
    posix_spawn_file_actions_t fa;
    pid_t pid;
    int st;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    if (!posix_spawn(&pid, ML_LAUNCHCTL, &fa, NULL, argv, environ))
        waitpid(pid, &st, 0);
    posix_spawn_file_actions_destroy(&fa);
}

/* LaunchAgents (sections 4.3, 12.1): agent a = 0 is the daemon, 1 the menu bar icon. Their
   plists differ only in the label and the argument, which is the label's last part. */
static const char *const Lbl[2] = { ML_AGENT_LABEL, ML_MENUBAR_LABEL };

static const char *plist(int a)
{
    snprintf(Plist, sizeof Plist, "%s/Library/LaunchAgents/%s.plist", Home, Lbl[a]);
    return Plist;
}

static int plist_text(char *buf, int cap, int a)
{
    char esc[PATH_MAX * 5 + 1], *o = esc;
    for (const char *s = Exe; *s; s++) {          /* XML-escape the path */
        const char *r = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : NULL;
        if (r) o = stpcpy(o, r); else *o++ = *s;
    }
    *o = 0;
    return snprintf(buf, cap,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict>\n"
        "<key>Label</key><string>%s</string>\n"
        "<key>ProgramArguments</key><array><string>%s</string><string>--%s</string></array>\n"
        "<key>RunAtLoad</key><true/>\n"
        "<key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>\n"
        "<key>ProcessType</key><string>Interactive</string>\n"
        "<key>LimitLoadToSessionType</key><string>Aqua</string>\n"
        "<key>AssociatedBundleIdentifiers</key><string>" ML_BUNDLE_ID "</string>\n"
        "</dict></plist>\n", Lbl[a], esc, Lbl[a] + sizeof "com.mouselet." - 1);
}

/* 1 if the plist on disk is exactly what we would write. */
static int agent_ok(int a)
{
    char want[8192], have[8192];
    int n = plist_text(want, sizeof want, a), fd = open(plist(a), O_RDONLY), r;
    if (fd < 0) return 0;
    r = (int)read(fd, have, sizeof have);
    close(fd);
    return r == n && !memcmp(want, have, n);
}

/* Turn agent a on (sections 7.5 step 2, 12.3): if its plist is missing or points elsewhere,
   write it, bootout, bootstrap; else, if it may not be running, bootstrap + kickstart (both are
   no-ops for a running service). There is no status file that tells whether the icon runs. */
static void agent_up(int a)
{
    char t[8192], tmp[PATH_MAX + 8], *slash;
    int n, fd, ok;
    if (agent_ok(a)) {
        if (a || !running()) {
            lctl("bootstrap", Dom, Plist);
            lctl("kickstart", Svc[a], NULL);
        }
        return;
    }
    n = plist_text(t, sizeof t, a);
    strcpy(tmp, plist(a));
    slash = strrchr(tmp, '/');
    *slash = 0;
    mkdir(tmp, 0755);                             /* ~/Library/LaunchAgents */
    *slash = '/';
    strcat(tmp, ".tmp");
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    ok = write(fd, t, n) == n;
    close(fd);
    if (!ok || rename(tmp, Plist)) { unlink(tmp); return; }
    lctl("bootout", Svc[a], NULL);
    lctl("bootstrap", Dom, Plist);
}

/* Unlink first: booting out the menu bar agent from its own process ends that process. */
static void agent_remove(int a)
{
    unlink(plist(a));
    lctl("bootout", Svc[a], NULL);
}

static void paths(void)
{
    char buf[PATH_MAX];
    uint32_t n = sizeof buf;
    Home = getenv("HOME");
    if (!Home || !*Home) {
        struct passwd *pw = getpwuid(getuid());
        Home = pw ? pw->pw_dir : "/";
    }
    if (_NSGetExecutablePath(buf, &n) || !realpath(buf, Exe))
        snprintf(Exe, sizeof Exe, "%s", buf);
    snprintf(Dom, sizeof Dom, "gui/%u", getuid());
    for (int a = 0; a < 2; a++)
        snprintf(Svc[a], sizeof Svc[a], "%s/%s", Dom, Lbl[a]);
}

static const char *sid(void) { return Sel[0] ? Sel : NULL; }

/* The selected mouse's config, else the global template (section 11.2). */
static void load_cfg(void)
{
    Loaded = !ml_config_load(sid(), &Cfg) || !ml_config_load(NULL, &Cfg);
}

/* One item per connected mouse in G (sections 11.5, 12.2): its name, " 2", " 3" for equal names
   in list order; in the mouse picker p tagged with its index, in the status menu (menu = 1)
   disabled and with its battery. Returns the count; leaves St as the last mouse's. */
static int lines(U id p, int menu)
{
    int n = running() ? G.ndevices : 0;
    char nm[ML_MAX_DEVICES][48], t[80];
    for (int i = 0; i < n; i++) {
        char dup[3] = " 1";
        ml_status_load(G.devices[i], &St);
        strcpy(nm[i], St.name[0] ? St.name : G.devices[i]);
        for (int j = 0; j < i; j++) dup[1] += !strcmp(nm[j], nm[i]);
        snprintf(t, sizeof t, menu && St.battery >= 0 ? "%s%s  %d%%%s" : "%s%s", nm[i],
                 dup[1] > '1' ? dup : "", St.battery, St.charging ? " charging" : "");
        if (menu) mi(p, t, 0); else item(p, t, i);
    }
    return n;
}

/* Section 11.5: keep the selected id, else select the first mouse; fill the picker; load St. */
static void devs(void)
{
    U id p = V[V_DEV];
    int n, k = -1;
    [p removeAllItems];
    n = lines(p, 0);
    for (int i = 0; i < n; i++)
        if (!strcmp(G.devices[i], Sel)) k = i;
    if (k < 0) {                                  /* gone (or none yet): first mouse */
        strcpy(Sel, n ? G.devices[0] : "");
        load_cfg();
        k = 0;
    }
    [p selectItemWithTag:k];
    [p setHidden:n < 2];
    [V[V_NAME] setHidden:n > 1];
    ml_status_load(sid(), &St);
}

/* ---------- actions in popups (section 7.3) ---------- */

static const char *const ItemName[12] = {
    "Default", "Do nothing", "Middle click", "Back", "Forward", "Mission Control", "App Expos\xC3\xA9",
    "Show Desktop", "Desktop left", "Desktop right", "Toggle wheel mode", "Gesture (hold and move)"
};
static const uint8_t ItemType[12] = {
    ML_ACT_DEFAULT, ML_ACT_NONE, ML_ACT_CLICK, ML_ACT_CLICK, ML_ACT_CLICK, ML_ACT_MISSION_CONTROL,
    ML_ACT_APP_EXPOSE, ML_ACT_SHOW_DESKTOP, ML_ACT_DESKTOP_LEFT, ML_ACT_DESKTOP_RIGHT,
    ML_ACT_WHEEL_TOGGLE, ML_ACT_GESTURE
};
#define G_ITEMS 0x7E2u   /* items allowed in gesture popups: 1, 5..10 */
static const uint16_t ClickCid[3] = { 0x0052, 0x0053, 0x0056 };   /* items 2..4 */

static uint16_t item_arg(int i) { return i >= 2 && i <= 4 ? ClickCid[i - 2] : 0; }

/* Item index for an action, -1 if none (KEY, or a click with no item). */
static int act_item(const ml_action *a, uint16_t cid)
{
    if (a->type == ML_ACT_CLICK && a->arg == cid) return 0;    /* own function == Default */
    for (int i = 0; i < 12; i++)
        if (ItemType[i] == a->type && a->type != ML_ACT_KEY && item_arg(i) == a->arg)
            return i;
    return -1;
}

/* Key labels (section 7.3). */
static const struct { uint8_t vk; char s[10]; } KeyName[] = {
    { 36, "Return" }, { 48, "Tab" }, { 49, "Space" }, { 51, "Delete" }, { 53, "Esc" },
    { 117, "Fwd Del" }, { 123, "\xE2\x86\x90" }, { 124, "\xE2\x86\x92" }, { 125, "\xE2\x86\x93" },
    { 126, "\xE2\x86\x91" }, { 115, "Home" }, { 119, "End" }, { 116, "Page Up" }, { 121, "Page Down" },
    { 122, "F1" }, { 120, "F2" }, { 99, "F3" }, { 118, "F4" }, { 96, "F5" }, { 97, "F6" },
    { 98, "F7" }, { 100, "F8" }, { 101, "F9" }, { 109, "F10" }, { 103, "F11" }, { 111, "F12" }
};

static const char *key_name(int vk)
{
    for (unsigned i = 0; i < sizeof KeyName / sizeof *KeyName; i++)
        if (KeyName[i].vk == vk) return KeyName[i].s;
    return NULL;
}

/* Rebuild popup i from its committed action. */
static void fill(int i)
{
    U id p = P[i];
    const ml_action *a = &Act[i];
    int btn = i < NG, sel;
    uint16_t cid = btn ? Cid[i] : 0;
    char t[64];

    [p removeAllItems];
    sel = act_item(a, cid);
    for (int k = 0; k < 12; k++)
        if ((btn || (G_ITEMS >> k & 1)) && (k != 10 || St.ss_feature) && (!item_arg(k) || item_arg(k) != cid))
            item(p, ItemName[k], k);
    if (sel < 0 || [p indexOfItemWithTag:sel] < 0) {   /* current action has no regular item */
        if (a->type == ML_ACT_KEY) {                     /* "Keystroke: ⌃⌥⇧⌘X" */
            static const struct { uint32_t m; char s[4]; } Mod[4] = {
                { ML_MOD_CTRL, "\xE2\x8C\x83" }, { ML_MOD_ALT, "\xE2\x8C\xA5" },
                { ML_MOD_SHIFT, "\xE2\x87\xA7" }, { ML_MOD_CMD, "\xE2\x8C\x98" } };
            const char *k = key_name(a->arg);
            char *o = stpcpy(t, "Keystroke: ");
            if ((a->mods & ML_MOD_FN) && !k) o = stpcpy(o, "fn ");
            for (int j = 0; j < 4; j++)
                if (a->mods & Mod[j].m) o = stpcpy(o, Mod[j].s);
            stpcpy(o, a->label[0] ? a->label : k ? k : "?");
        } else if (sel >= 0) {
            strcpy(t, ItemName[sel]);
        } else {
            ml_action_format(a, t, sizeof t);
        }
        item(p, t, 99);
        sel = 99;
    }
    item(p, "Record keystroke\xE2\x80\xA6", 100);
    [p selectItemWithTag:sel];
}

/* ---------- layout (fixed frames, top-down) ---------- */

static void place(U id v, CGFloat x, CGFloat w, CGFloat rowh)
{
    if (!v) return;
    CGFloat h = [v intrinsicContentSize].height;
    if (h <= 0 || h > rowh) h = rowh;
    [v setFrame:NSMakeRect(x, Hgt - Top - rowh + (rowh - h) / 2, w, h)];
}

static void row(U id l, U id c, U id v, CGFloat cw)
{
    place(l, 20, 156, 28);
    place(c, 180, cw, 28);
    place(v, 376, 44, 28);
    Top += 30;
}

static void section(int h)
{
    place(V[h], 20, 400, 26);
    Top += 30;
}

static void layout(void)
{
    Hgt = 549 + 42 * (ShowPerm[0] + ShowPerm[1]) + 30 * NB;   /* = final Top below */
    [W setContentSize:NSMakeSize(440, Hgt)];
    Top = 13;
    place(V[V_NAME], 20, 400, 26);                /* label or mouse picker, one centre line */
    place(V[V_DEV], 17, 300, 26);
    Top += 23;
    place(V[V_BATT], 20, 400, 17);
    Top += 21;
    for (int i = 0; i < 2; i++)
        if (ShowPerm[i]) {
            Top += 4;
            place(V[V_PL0 + 2 * i], 20, 300, 36);
            place(V[V_PB0 + 2 * i], 330, 90, 36);
            Top += 38;
        }
    section(V_H0);
    row(V[V_LDPI], V[V_SDPI], V[V_VDPI], 190);
    section(V_H1);
    row(V[V_LWHEEL], V[V_PWHEEL], nil, 240);
    row(V[V_LSS], V[V_SSS], V[V_VSS], 190);
    row(V[V_LTQ], V[V_STQ], V[V_VTQ], 190);
    place(V[V_INV], 20, 400, 24);
    Top += 26;
    section(V_H2);
    for (int i = 0; i < NB; i++) row(L[i], P[i], nil, 240);
    section(V_H3);
    for (int g = NG; g < NP; g++) row(L[g], P[g], nil, 240);
    Top += 12;
    CGFloat rw = [V[V_RESTORE] intrinsicContentSize].width;
    place(V[V_AUTO], 20, 392 - rw, 30);
    place(V[V_RESTORE], 420 - rw, rw, 30);
    Top += 26;
    place(V[V_BAR], 20, 392 - rw, 22);
}

/* ---------- state <-> controls ---------- */

/* Rebuild the button rows if the set of CIDs changed. Returns 1 if it did. */
static int button_rows(void)
{
    uint16_t want[ML_MAX_BUTTONS];
    int n = Conn ? St.nbuttons : Cfg.nbuttons;
    static const struct { uint16_t cid; char s[18]; } Name[] = {
        { 0x0052, "Middle button" }, { 0x0053, "Back button" }, { 0x0056, "Forward button" },
        { 0x00C4, "Wheel mode button" }, { 0x00C3, "Gesture button" },
        /* Names from the HID++ control-ID table (Solaar special_keys.py). */
        { 0x00FD, "DPI button" }, { 0x00ED, "DPI button" },
        { 0x005B, "Wheel tilt left" }, { 0x005D, "Wheel tilt right" },
        { 0x01A0, "Haptic button" } };
    char b[18];
    if (n > ML_MAX_BUTTONS) n = ML_MAX_BUTTONS;
    for (int i = 0; i < n; i++) want[i] = Conn ? St.buttons[i] : Cfg.buttons[i].cid;
    if (n == NB && !memcmp(want, Cid, n * sizeof *want)) return 0;
    for (int i = 0; i < NB; i++) {
        [L[i] removeFromSuperview];
        [P[i] removeFromSuperview];
    }
    NB = n;
    memcpy(Cid, want, n * sizeof *want);
    for (int i = 0; i < n; i++) {
        snprintf(b, sizeof b, "Button 0x%04X", Cid[i]);
        for (unsigned j = 0; j < sizeof Name / sizeof *Name; j++)
            if (Name[j].cid == Cid[i]) strcpy(b, Name[j].s);
        L[i] = mk(K_LABEL, 0, 0, b, [W contentView]);
        P[i] = mk(K_POPUP, A_PICK, i, NULL, [W contentView]);
    }
    return 1;
}

static int snap(int v)
{
    if (St.dpi_max > 0 && St.dpi_step > 0)
        v = St.dpi_min + (v - St.dpi_min + St.dpi_step / 2) / St.dpi_step * St.dpi_step;
    return v;
}

static void set_slider(int s, int v)
{
    [V[s] setIntValue:v];
    char t[12];
    snprintf(t, sizeof t, "%d", ival(s));
    [V[s + 1] setStringValue:S(t)];   /* value label follows its slider in V[] */
}

/* Section 7.4 "initial values": config if present and not keep, else device, else default. */
static void values(void)
{
    int has = St.dpi_max > 0;
    [V[V_SDPI] setMinValue:has ? St.dpi_min : 200];
    [V[V_SDPI] setMaxValue:has ? St.dpi_max : 8000];
    set_slider(V_SDPI, snap(Cfg.dpi ? Cfg.dpi : St.dpi ? St.dpi : 1000));
    [V[V_PWHEEL] selectItemWithTag:Cfg.wheel_mode ? Cfg.wheel_mode : St.wheel_mode ? St.wheel_mode : ML_WHEEL_SMART];
    set_slider(V_SSS, Loaded && Cfg.wheel_mode ? Cfg.ss_threshold :
                      St.ss_threshold ? St.ss_threshold : Cfg.ss_threshold);
    set_slider(V_STQ, Cfg.wheel_torque ? Cfg.wheel_torque : St.wheel_torque ? St.wheel_torque : 50);
    set_on(V_INV, Cfg.wheel_invert >= 0 ? Cfg.wheel_invert : Conn && St.wheel_invert);
    for (int i = 0; i < NB; i++) {
        memset(&Act[i], 0, sizeof Act[i]);
        for (int j = 0; j < Cfg.nbuttons; j++)
            if (Cfg.buttons[j].cid == Cid[i]) Act[i] = Cfg.buttons[j].act;
        fill(i);
    }
    for (int g = 0; g < ML_G_COUNT; g++) {
        Act[NG + g] = Cfg.gesture[g];
        fill(NG + g);
    }
}

static int wheel_sel(void) { return (int)[[V[V_PWHEEL] selectedItem] tag]; }

static void states(void)
{
    int wheel = Conn && St.ss_feature, mode = wheel_sel(), gest = 0;
    en(V[V_SDPI], V[V_LDPI], V[V_VDPI], Conn && St.dpi_max > 0);
    en(V[V_PWHEEL], V[V_LWHEEL], nil, wheel);
    en(V[V_SSS], V[V_LSS], V[V_VSS], wheel && mode == ML_WHEEL_SMART);
    en(V[V_STQ], V[V_LTQ], V[V_VTQ], Conn && St.torque_cap && mode != ML_WHEEL_FREE);
    en(V[V_INV], nil, nil, Conn && St.invert_cap);
    for (int i = 0; i < NB; i++) {
        en(P[i], L[i], nil, Conn);
        gest |= Act[i].type == ML_ACT_GESTURE;
    }
    for (int g = NG; g < NP; g++) en(P[g], L[g], nil, Conn && gest);
}

static void header(void)
{
    int run = running();
    char b[64];
    Conn = run && St.connected;
    [V[V_NAME] setStringValue:S(!run ? "Background service is not running" :
                                !St.connected ? "No mouse connected" : St.name)];
    b[0] = 0;
    if (Conn && St.battery >= 0)
        snprintf(b, sizeof b, "Battery %d%%%s", St.battery, St.charging ? " \xC2\xB7 charging" : "");
    [V[V_BATT] setStringValue:S(b)];
}

/* Rows 3 and 4 plus the 1 s re-check timer (section 7.5). Returns 1 if Input Monitoring
   just flipped to granted. */
static int perms(void)
{
    int want[2], flipped, changed = 0;
    /* The daemon's own answer wins: a process that was running when the grant was made can keep
       seeing "denied", so a fresh daemon reporting perm_input=1 is the reliable signal. */
    want[0] = !G.perm_input &&
              IOHIDCheckAccess(kIOHIDRequestTypeListenEvent) != kIOHIDAccessTypeGranted;
    want[1] = ml_config_needs_post(&Cfg) &&
              IOHIDCheckAccess(kIOHIDRequestTypePostEvent) != kIOHIDAccessTypeGranted;
    flipped = ShowPerm[0] && !want[0];
    for (int i = 0; i < 2; i++)
        if (want[i] != ShowPerm[i]) {
            ShowPerm[i] = want[i];
            [V[V_PL0 + 2 * i] setHidden:!want[i]];
            [V[V_PB0 + 2 * i] setHidden:!want[i]];
            changed = 1;
        }
    if (changed) layout();
    if ((want[0] || want[1]) && !Tick)
        Tick = [C(NSTimer) scheduledTimerWithTimeInterval:1 target:D selector:@selector(tick)
                                                 userInfo:nil repeats:YES];
    else if (!want[0] && !want[1] && Tick) {
        [Tick invalidate];
        Tick = nil;
    }
    return flipped;
}

/* Save c as the selected mouse's config, tell the daemon (sections 7.4, 11.5). Its autostart
   and menubar lines only count in the global file, written here when no mouse is selected. */
static void commit(ml_config *c)
{
    c->autostart = on(V_AUTO);
    c->menubar = on(V_BAR);
    Cfg = *c;
    Loaded = 1;
    ml_config_save(sid(), c);
    ml_notify(ML_NOTE_RELOAD);
    states();
    perms();
}

/* Build the complete config from the controls. */
static void save(void)
{
    ml_config c = Cfg;
    if (Conn) {
        c.dpi = St.dpi_max > 0 ? ival(V_SDPI) : 0;
        c.wheel_mode = St.ss_feature ? wheel_sel() : ML_WHEEL_KEEP;
        c.ss_threshold = ival(V_SSS);
        c.wheel_torque = St.torque_cap ? ival(V_STQ) : 0;
        c.wheel_invert = St.invert_cap ? on(V_INV) : -1;
    }
    c.nbuttons = NB;
    for (int i = 0; i < NB; i++) {
        c.buttons[i].cid = Cid[i];
        c.buttons[i].act = Act[i];
    }
    memcpy(c.gesture, &Act[NG], sizeof c.gesture);
    commit(&c);
}

/* ---------- keystroke recording (section 7.3) ---------- */

static NSAlert *alert(U NSString *msg, U NSString *ok)
{
    NSAlert *a = [C(NSAlert) new];
    [a setMessageText:msg];
    if (ok) [a addButtonWithTitle:ok];
    [a addButtonWithTitle:@"Cancel"];
    return a;
}

static void rec_key(U NSEvent *e)
{
    int vk = [e keyCode];
    uint32_t m = (uint32_t)[e modifierFlags] & MODS;
    ml_action *a = &Act[RecIdx];
    const char *k;
    if (vk > 127) return;
    if (vk < 96) m &= ~ML_MOD_FN;                     /* fn kept only for 96..126 */
    if (vk != 53 || m) {                              /* Escape alone aborts */
        memset(a, 0, sizeof *a);
        a->type = ML_ACT_KEY;
        a->arg = (uint16_t)vk;
        a->mods = m;
        if ((k = key_name(vk))) {
            strcpy(a->label, k);
        } else {
            const char *u = [[[e charactersIgnoringModifiers] uppercaseString] UTF8String];
            int n = u ? (int)strlen(u) : 0, bad = !n;
            if (n > 11)
                for (n = 11; n > 0 && ((unsigned char)u[n] & 0xC0) == 0x80; n--) ;   /* char boundary */
            for (int j = 0; j < n; j++) {
                unsigned char ch = (unsigned char)u[j];
                a->label[j] = ch == ':' ? ';' : (char)ch;
                bad |= ch < 0x20 || ch == 0x7F ||                             /* control chars */
                       (ch == 0xEF && (unsigned char)u[j + 1] >= 0x9C &&
                        (unsigned char)u[j + 1] <= 0xA3);                       /* U+F700..U+F8FF */
            }
            if (bad) snprintf(a->label, sizeof a->label, "Key %d", vk);
        }
        Recorded = 1;
    }
    [W endSheet:[Alert window]];
}

/* Recording sheet: an alert with only a Cancel button plus a local key-down monitor. */
static void rec_start(int i)
{
    RecIdx = i;
    Recorded = 0;
    Alert = alert(@"Press a key combination", nil);
    Mon = [C(NSEvent) addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
                                                   handler:^NSEvent *(NSEvent *e) { rec_key(e); return nil; }];
    [Alert beginSheetModalForWindow:W completionHandler:^(NSModalResponse r) {
        [C(NSEvent) removeMonitor:Mon];
        Mon = nil;
        Alert = nil;
        fill(RecIdx);                     /* restores the previous selection when aborted */
        if (Recorded) save();
    }];
}

/* ---------- refresh from status ---------- */

static void status_note(CFNotificationCenterRef c, void *o, CFNotificationName n, const void *obj,
                        CFDictionaryRef u)
{
    /* Deferred to the default run-loop mode: never runs while a slider or menu is tracking. */
    [D performSelector:@selector(refresh) withObject:nil afterDelay:0];
}

static void restore(void)
{
    if ([alert(@"Restore default settings?", @"Restore Defaults") runModal] != NSAlertFirstButtonReturn) return;
    ml_config c = Cfg;
    c.dpi = Conn ? St.dpi_default : 0;
    c.wheel_mode = ML_WHEEL_SMART;
    c.ss_threshold = 12;
    c.wheel_torque = 0;
    c.wheel_invert = 0;
    memset(c.buttons, 0, sizeof c.buttons);
    c.nbuttons = NB;
    for (int i = 0; i < NB; i++) c.buttons[i].cid = Cid[i];
    memset(c.gesture, 0, sizeof c.gesture);
    for (int g = 0; g < ML_G_COUNT; g++) c.gesture[g].type = ML_ACT_NONE;
    commit(&c);
    values();
    states();
}

/* Section 12.2: run the settings window as a separate process, at most one at a time. */
static void open_settings(void)
{
    static char *argv[] = { Exe, NULL };
    if (Kid > 0 && !kill(Kid, 0))
        [[C(NSRunningApplication) runningApplicationWithProcessIdentifier:Kid]
            activateWithOptions:NSApplicationActivateAllWindows];
    else
        posix_spawn(&Kid, Exe, NULL, NULL, argv, environ);   /* on failure Kid stays dead or 0 */
}

/* ---------- delegate / targets ---------- */

@implementation MXUI
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(id)app { return !Bar; }
- (BOOL)applicationShouldHandleReopen:(id)app hasVisibleWindows:(BOOL)v
{
    if (Bar) open_settings();
    return !Bar;
}
/* Section 12.2: the menu is rebuilt from the status files each time it opens; nothing else runs. */
- (void)menuNeedsUpdate:(U NSMenu *)m
{
    ml_status_load(NULL, &G);
    [m removeAllItems];
    if (!lines(m, 1))
        mi(m, running() ? "No mouse connected" : "Background service is not running", 0);
    [m addItem:[C(NSMenuItem) separatorItem]];
    mi(m, "Open Mouselet Settings\xE2\x80\xA6", A_OPEN << 5);
    mi(m, "Hide Menu Bar Icon", A_AUTO << 5 | 1);     /* = "Show in menu bar" turned off */
}
- (void)applicationDidFinishLaunching:(id)n
{
    if (Bar) return;
    [W center];
    [W makeKeyAndOrderFront:nil];
    [[C(NSApplication) sharedApplication] activateIgnoringOtherApps:YES];
    ml_notify(ML_NOTE_RELOAD);
}
- (void)refresh
{
    ml_status_load(NULL, &G);
    devs();
    header();
    int rebuilt = button_rows();
    values();
    states();
    if (rebuilt) layout();
    perms();
}
- (void)tick
{
    /* While Input Monitoring looks missing, restart the daemon every 2 s: only a fresh process
       is sure to see a new grant. Its status notification then hides the row via refresh. */
    static int n;
    int flipped = perms();
    if (G.perm_input) return;
    if (flipped || (ShowPerm[0] && (++n & 1) == 0)) lctl("kickstart", "-k", Svc[0]);
}
- (void)act:(id)c
{
    int t = (int)[c tag], i = t & 31;
    switch (t >> 5) {
    case A_SLIDE:
        set_slider(i, i == V_SDPI ? snap([c intValue]) : [c intValue]);
        break;
    case A_PICK:
        t = (int)[[c selectedItem] tag];
        if (t == 100) { rec_start(i); return; }
        if (t < 99) {
            memset(&Act[i], 0, sizeof Act[i]);
            Act[i].type = ItemType[t];
            Act[i].arg = item_arg(t);
        }
        fill(i);
        break;
    case A_GRANT:
        IOHIDRequestAccess(i ? kIOHIDRequestTypePostEvent : kIOHIDRequestTypeListenEvent);
        [[C(NSWorkspace) sharedWorkspace] openURL:[C(NSURL) URLWithString:i ?
            @"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility" :
            @"x-apple.systempreferences:com.apple.preference.security?Privacy_ListenEvent"]];
        perms();
        return;
    case A_RESTORE: restore(); return;
    case A_DEV:                       /* select a mouse: reload everything, write nothing */
        strcpy(Sel, G.devices[[[c selectedItem] tag]]);
        load_cfg();
        [self refresh];
        return;
    case A_AUTO: {                    /* only the global config (sections 11.5, 12.3); i = agent */
        ml_config g;
        int v = [c state] == NSControlStateValueOn;
        ml_config_load(NULL, &g);
        *(i ? &g.menubar : &g.autostart) = v;
        ml_config_save(NULL, &g);
        if (v) agent_up(i); else agent_remove(i);
        if (Bar) exit(0);             /* "Hide Menu Bar Icon": the bootout has normally ended us */
        return;
    }
    case A_OPEN: open_settings(); return;
    }
    save();
}
@end

/* ---------- entry ---------- */

static void menu(U NSMenu *bar, U NSString *title, U NSString *item, SEL a, U NSString *key)
{
    NSMenu *m = [[C(NSMenu) alloc] initWithTitle:title];
    [m addItemWithTitle:item action:a keyEquivalent:key];
    [[bar addItemWithTitle:title action:NULL keyEquivalent:@""] setSubmenu:m];
}

static int app_main(int icon)
{
    if (!dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW)) return 1;
    @autoreleasepool {
        U NSApplication *app = [C(NSApplication) sharedApplication];
        static const char *const gname[ML_G_COUNT] = { "Tap", "Move up", "Move down", "Move left", "Move right" };

        paths();
        D = [MXUI new];
        [app setDelegate:(id)D];
        if (icon) {                      /* section 12.1: accessory app owning one status item */
            signal(SIGCHLD, SIG_IGN);    /* settings children never become zombies */
            [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
            Bar = [[C(NSStatusBar) systemStatusBar] statusItemWithLength:NSSquareStatusItemLength];
            [[Bar button] setImage:[C(NSImage) imageWithSystemSymbolName:@"computermouse"
                                                accessibilityDescription:@"Mouselet"]];
            NSMenu *m = [[C(NSMenu) alloc] initWithTitle:@""];
            [m setDelegate:(id)D];
            [Bar setMenu:m];
            [app run];
            return 0;
        }

        setsid();   /* when started from the menu bar: leave its process group, so that booting
                       out the menu bar agent (launchd kills the job's group) spares this window */

        /* 1. config and status; 2. LaunchAgents (sections 7.5, 12.3) */
        Loaded = !ml_config_load(NULL, &Cfg);   /* global: autostart, menubar, and the template */
        ml_status_load(NULL, &G);
        for (int a = 0; a < 2; a++)
            if (a ? Cfg.menubar : Cfg.autostart) agent_up(a);

        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSMenu *bar = [[C(NSMenu) alloc] initWithTitle:@""];
        menu(bar, @"Mouselet", @"Quit Mouselet", @selector(terminate:), @"q");
        menu(bar, @"File", @"Close Window", @selector(performClose:), @"w");
        [app setMainMenu:bar];

        W = [[C(NSWindow) alloc] initWithContentRect:NSMakeRect(0, 0, 440, 560)
                                           styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                     NSWindowStyleMaskMiniaturizable
                                             backing:NSBackingStoreBuffered defer:YES];
        [W setReleasedWhenClosed:NO];
        [W setTitle:@"Mouselet"];

        for (int i = 0; i < NV; i++) {
            V[i] = mk(VT[i].kind, VT[i].act, VT[i].tag, VT[i].text, [W contentView]);
            [V[i] setHidden:i >= V_PL0 && i <= V_PB1];
        }
        [V[V_NAME] setFont:[C(NSFont) boldSystemFontOfSize:15]];
        [V[V_BATT] setTextColor:[C(NSColor) secondaryLabelColor]];
        [V[V_SSS] setMaxValue:50];
        set_on(V_AUTO, Cfg.autostart);
        set_on(V_BAR, Cfg.menubar);
        item(V[V_PWHEEL], "SmartShift (automatic)", ML_WHEEL_SMART);
        item(V[V_PWHEEL], "Ratchet", ML_WHEEL_RATCHET);
        item(V[V_PWHEEL], "Free spin", ML_WHEEL_FREE);
        for (int g = 0; g < ML_G_COUNT; g++) {
            L[NG + g] = mk(K_LABEL, 0, 0, gname[g], [W contentView]);
            P[NG + g] = mk(K_POPUP, A_PICK, NG + g, NULL, [W contentView]);
        }

        devs();
        header();
        button_rows();
        values();
        states();
        layout();
        perms();                         /* 3. Input Monitoring, 4. Accessibility */

        CFNotificationCenterAddObserver(CFNotificationCenterGetDarwinNotifyCenter(), NULL, status_note,
                                        CFSTR(ML_NOTE_STATUS), NULL,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
        [app run];
    }
    return 0;
}

int ui_main(void) { return app_main(0); }
int menubar_main(void) { return app_main(1); }
