/* ui.m - settings window (DESIGN.md section 7) and menu bar icon (`--menubar`, section 12).
   AppKit is never linked: it is dlopen()ed in app_main and every class is looked up at run time
   with objc_getClass. The header is imported for declarations only.
   Views are held __unsafe_unretained: their superview owns them. */
#import <AppKit/AppKit.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <objc/runtime.h>
#include <pwd.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "mouselet.h"

#define C(n) ((Class)objc_getClass(#n))
#ifndef ML_LAUNCHCTL                 /* test builds may point this at a fake */
#define ML_LAUNCHCTL "/bin/launchctl"
#endif
#define NG 8                         /* index of the first gesture popup in P[] / L[] / Act[] */
#define NP (NG + ML_G_COUNT)
#define G_ITEMS 0x7E2u               /* items allowed in gesture popups: 1, 5..10 */
#define U __unsafe_unretained

extern char **environ;

@interface MXUI : NSObject @end

/* Fixed views, created from table VT in this order (= the window's subview order). */
enum { V_NAME, V_BATT, V_PL0, V_PB0, V_PL1, V_PB1, V_H0, V_LDPI, V_SDPI, V_VDPI, V_H1, V_LWHEEL,
       V_PWHEEL, V_LSS, V_SSS, V_VSS, V_LTQ, V_STQ, V_VTQ, V_INV, V_H2, V_H3, V_AUTO, V_BAR, V_RESTORE,
       V_DEV, NV };
enum { K_LABEL, K_HEAD, K_WRAP, K_BUTTON, K_SLIDER, K_POPUP, K_CHECK };
enum { A_NONE, A_SLIDE, A_SAVE, A_PICK, A_GRANT, A_AUTO, A_RESTORE, A_DEV, A_OPEN };  /* tag = act << 5 | i */
/* Frame: row top y below the top of group g (0 window, 1 permission rows, 2 below them, 3 below
   the button rows), row height h. w 0: up to the Restore button; x 0: that button. */
static const struct { uint8_t kind, act, tag, g; int16_t x, w, h, y; const char *text; } VT[NV] = {
    { K_HEAD,   0,         0,      0,  20, 400, 26,  13, "" },
    { K_LABEL,  0,         0,      0,  20, 400, 17,  36, "" },
    { K_WRAP,   0,         0,      1,  20, 300, 36,  61,
      "Input Monitoring is required to talk to the mouse." },
    { K_BUTTON, A_GRANT,   0,      1, 330,  90, 36,  61, "Grant\xE2\x80\xA6" },
    { K_WRAP,   0,         0,      1,  20, 300, 36,  61,
      "Accessibility is required for keystroke and desktop actions." },
    { K_BUTTON, A_GRANT,   1,      1, 330,  90, 36,  61, "Grant\xE2\x80\xA6" },
    { K_HEAD,   0,         0,      2,  20, 400, 26,   0, "Pointer" },
    { K_LABEL,  0,         0,      2,  20, 156, 28,  30, "Pointer speed (DPI)" },
    { K_SLIDER, A_SLIDE,   V_SDPI, 2, 180, 190, 28,  30, NULL },
    { K_LABEL,  0,         0,      2, 376,  44, 28,  30, "" },
    { K_HEAD,   0,         0,      2,  20, 400, 26,  60, "Wheel" },
    { K_LABEL,  0,         0,      2,  20, 156, 28,  90, "Scroll wheel" },
    { K_POPUP,  A_SAVE,    0,      2, 180, 240, 28,  90, NULL },
    { K_LABEL,  0,         0,      2,  20, 156, 28, 120, "SmartShift sensitivity" },
    { K_SLIDER, A_SLIDE,   V_SSS,  2, 180, 190, 28, 120, NULL },
    { K_LABEL,  0,         0,      2, 376,  44, 28, 120, "" },
    { K_LABEL,  0,         0,      2,  20, 156, 28, 150, "Ratchet force" },
    { K_SLIDER, A_SLIDE,   V_STQ,  2, 180, 190, 28, 150, NULL },
    { K_LABEL,  0,         0,      2, 376,  44, 28, 150, "" },
    { K_CHECK,  A_SAVE,    0,      2,  20, 400, 24, 180, "Reverse scroll direction (this mouse only)" },
    { K_HEAD,   0,         0,      2,  20, 400, 26, 206, "Buttons" },
    { K_HEAD,   0,         0,      3,  20, 400, 26,   0, "Gestures" },
    { K_CHECK,  A_AUTO,    0,      3,  20,   0, 30, 192, "Run in the background at login" }, /* tag = agent */
    { K_CHECK,  A_AUTO,    1,      3,  20,   0, 22, 218, "Show in menu bar" },
    { K_BUTTON, A_RESTORE, 0,      3,   0,   0, 30, 192, "Restore Defaults" },
    { K_POPUP,  A_DEV,     0,      0,  17, 300, 26,  13, NULL }, /* mouse picker, in V_NAME's place */
};
/* Popup items (section 7.3); the index is the item's tag. */
static const struct { char name[25]; uint8_t type; uint16_t arg; } Item[13] = {
    { "Default", ML_ACT_DEFAULT, 0 }, { "Do nothing", ML_ACT_NONE, 0 },
    { "Middle click", ML_ACT_CLICK, 0x52 }, { "Back", ML_ACT_CLICK, 0x53 }, { "Forward", ML_ACT_CLICK, 0x56 },
    { "Mission Control", ML_ACT_MISSION_CONTROL, 0 }, { "App Expos\xC3\xA9", ML_ACT_APP_EXPOSE, 0 },
    { "Show Desktop", ML_ACT_SHOW_DESKTOP, 0 }, { "Desktop left", ML_ACT_DESKTOP_LEFT, 0 },
    { "Desktop right", ML_ACT_DESKTOP_RIGHT, 0 }, { "Toggle wheel mode", ML_ACT_WHEEL_TOGGLE, 0 },
    { "Gesture (hold and move)", ML_ACT_GESTURE, 0 }, { "Horizontal scroll (hold)", ML_ACT_HSCROLL, 0 }
};
static const struct { uint16_t cid; char s[18]; } BName[] = {
    { 0x0052, "Middle button" }, { 0x0053, "Back button" }, { 0x0056, "Forward button" },
    { 0x00C4, "Wheel mode button" }, { 0x00C3, "Gesture button" },
    /* Names from the HID++ control-ID table (Solaar special_keys.py). */
    { 0x00FD, "DPI button" }, { 0x00ED, "DPI button" },
    { 0x005B, "Wheel tilt left" }, { 0x005D, "Wheel tilt right" }, { 0x01A0, "Haptic button" }
};
static const struct { uint8_t vk; char s[10]; } KeyName[] = {
    { 36, "Return" }, { 48, "Tab" }, { 49, "Space" }, { 51, "Delete" }, { 53, "Esc" },
    { 117, "Fwd Del" }, { 123, "\xE2\x86\x90" }, { 124, "\xE2\x86\x92" }, { 125, "\xE2\x86\x93" },
    { 126, "\xE2\x86\x91" }, { 115, "Home" }, { 119, "End" }, { 116, "Page Up" }, { 121, "Page Down" },
    { 122, "F1" }, { 120, "F2" }, { 99, "F3" }, { 118, "F4" }, { 96, "F5" }, { 97, "F6" },
    { 98, "F7" }, { 100, "F8" }, { 101, "F9" }, { 109, "F10" }, { 103, "F11" }, { 111, "F12" }
};
static const struct { uint32_t m; char s[4]; } Mod[4] = {
    { ML_MOD_CTRL, "\xE2\x8C\x83" }, { ML_MOD_ALT, "\xE2\x8C\xA5" },
    { ML_MOD_SHIFT, "\xE2\x87\xA7" }, { ML_MOD_CMD, "\xE2\x8C\x98" } };
static const char *const Lbl[2] = { ML_AGENT_LABEL, ML_MENUBAR_LABEL };   /* LaunchAgent a */

static MXUI *D;
static NSWindow *W;
static NSAlert *Alert;                   /* the recording sheet while it is up */
static id Mon, Bar;                      /* Bar: the status item, non-nil only in --menubar mode */
static U id Tick, V[NV], P[NP], L[NP];
static ml_action Act[NP];                /* committed action of each popup */
static uint16_t Cid[ML_MAX_BUTTONS];
static int NB, RecIdx, Recorded, ShowPerm[2], Loaded, Conn;
static ml_config Cfg;                    /* selected mouse's config (template if it has none) */
static ml_status St, G;                  /* selected mouse's status; global status */
static char Sel[ML_ID_LEN];              /* selected mouse id, "" if none (section 11.5) */
static CGFloat Hgt;
static char Exe[PATH_MAX], Esc[PATH_MAX * 5 + 1], Plist[2][PATH_MAX], Dom[24], Svc[2][48];
static pid_t Kid;                        /* --menubar: last settings process spawned */

static NSString *S(const char *s) { return [C(NSString) stringWithUTF8String:s]; }
static int on(int v) { return [V[v] state] == NSControlStateValueOn; }
static void set_on(int v, int b) { [V[v] setState:b ? NSControlStateValueOn : NSControlStateValueOff]; }
static int ival(int v) { return [V[v] intValue]; }
static int wheel_sel(void) { return (int)[[V[V_PWHEEL] selectedItem] tag]; }
static const char *sid(void) { return Sel[0] ? Sel : NULL; }
static int running(void) { return G.pid > 0 && kill(G.pid, 0) == 0; }

static id mk(int kind, int act, int tag, const char *text)
{
    NSString *s = text ? S(text) : nil;
    SEL a = @selector(act:);
    id v = kind == K_WRAP ? [C(NSTextField) wrappingLabelWithString:s] :
           kind == K_BUTTON ? [C(NSButton) buttonWithTitle:s target:D action:a] :
           kind == K_CHECK ? [C(NSButton) checkboxWithTitle:s target:D action:a] :
           kind == K_SLIDER ? [C(NSSlider) sliderWithValue:1 minValue:1 maxValue:100 target:D action:a] :
           kind == K_POPUP ? [[C(NSPopUpButton) alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO] :
           [C(NSTextField) labelWithString:s];
    if (kind == K_WRAP) [v setPreferredMaxLayoutWidth:300];
    if (kind == K_HEAD) [v setFont:[C(NSFont) boldSystemFontOfSize:13]];
    if (kind == K_SLIDER) [v setContinuous:NO];
    if (kind == K_POPUP) [v setTarget:D];
    if (kind == K_POPUP) [v setAction:a];
    [v setTag:act << 5 | tag];
    [[W contentView] addSubview:v];
    return v;
}

/* Label and popup of button row r (< NG) or gesture row r. */
static void popup_row(int r, const char *label)
{
    L[r] = mk(K_LABEL, 0, 0, label);
    P[r] = mk(K_POPUP, A_PICK, r, NULL);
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

/* Enable a control and dim its labels with it. */
static void en(U id c, U id l, U id v, int e)
{
    [c setEnabled:e];
    [l setAlphaValue:e ? 1 : 0.4];
    [v setAlphaValue:e ? 1 : 0.4];
}

static const char *key_name(int vk)
{
    for (unsigned i = 0; i < sizeof KeyName / sizeof *KeyName; i++)
        if (KeyName[i].vk == vk) return KeyName[i].s;
    return NULL;
}

static void lctl(const char *a, const char *b, const char *c)
{
    char *argv[] = { "launchctl", (char *)a, (char *)b, (char *)c, NULL };
    posix_spawn_file_actions_t fa;
    pid_t pid;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    if (!posix_spawn(&pid, ML_LAUNCHCTL, &fa, NULL, argv, environ)) waitpid(pid, NULL, 0);
    posix_spawn_file_actions_destroy(&fa);
}

/* Turn agent a on (0 the daemon, 1 the menu bar icon: the plists differ only in the label and the
   argument, the label's last part). If its plist is missing or points elsewhere, write it, bootout,
   bootstrap; else, if it may not be running, bootstrap + kickstart (no-ops for a running service).
   No status file tells whether the icon runs. */
static void agent_up(int a)
{
    char t[8192], have[8192], tmp[PATH_MAX + 8];
    int n = snprintf(t, sizeof t, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict>\n<key>Label</key><string>%s</string>\n"
        "<key>ProgramArguments</key><array><string>%s</string><string>--%s</string></array>\n"
        "<key>RunAtLoad</key><true/>\n<key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>\n"
        "<key>ProcessType</key><string>Interactive</string>\n"
        "<key>LimitLoadToSessionType</key><string>Aqua</string>\n"
        "<key>AssociatedBundleIdentifiers</key><string>" ML_BUNDLE_ID "</string>\n</dict></plist>\n",
        Lbl[a], Esc, Lbl[a] + sizeof "com.mouselet." - 1);
    int fd = open(Plist[a], O_RDONLY), r = fd < 0 ? -1 : (int)read(fd, have, sizeof have), ok;
    if (fd >= 0) close(fd);
    if (r == n && !memcmp(t, have, n)) {          /* already exactly ours */
        if (a || !running()) {
            lctl("bootstrap", Dom, Plist[a]);
            lctl("kickstart", Svc[a], NULL);
        }
        return;
    }
    strcpy(tmp, Plist[a]);
    *strrchr(tmp, '/') = 0;
    mkdir(tmp, 0755);                             /* ~/Library/LaunchAgents */
    strcat(strcpy(tmp, Plist[a]), ".tmp");
    if ((fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0) return;
    ok = write(fd, t, n) == n;
    close(fd);
    if (!ok || rename(tmp, Plist[a])) {
        unlink(tmp);
        return;
    }
    lctl("bootout", Svc[a], NULL);
    lctl("bootstrap", Dom, Plist[a]);
}

static void paths(void)
{
    char buf[PATH_MAX], *o = Esc;
    uint32_t n = sizeof buf;
    const char *home = getenv("HOME");
    struct passwd *pw;
    if (!home || !*home) home = (pw = getpwuid(getuid())) ? pw->pw_dir : "/";
    if (_NSGetExecutablePath(buf, &n) || !realpath(buf, Exe)) snprintf(Exe, sizeof Exe, "%s", buf);
    for (const char *s = Exe; *s; s++) {          /* XML-escaped for the plists */
        const char *r = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : NULL;
        if (r) o = stpcpy(o, r); else *o++ = *s;
    }
    snprintf(Dom, sizeof Dom, "gui/%u", getuid());
    for (int a = 0; a < 2; a++) {
        snprintf(Svc[a], sizeof Svc[a], "%s/%s", Dom, Lbl[a]);
        snprintf(Plist[a], PATH_MAX, "%s/Library/LaunchAgents/%s.plist", home, Lbl[a]);
    }
}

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

/* Rebuild popup i from its committed action. */
static void fill(int i)
{
    U id p = P[i];
    const ml_action *a = &Act[i];
    uint16_t cid = i < NG ? Cid[i] : 0;
    int sel = a->type == ML_ACT_CLICK && a->arg == cid ? 0 : -1;   /* own function == Default */
    char t[64], *o;
    const char *k = key_name(a->arg);
    for (int j = 0; j < 13 && sel < 0; j++)
        if (Item[j].type == a->type && Item[j].arg == a->arg) sel = j;
    [p removeAllItems];
    for (int j = 0; j < 13; j++)
        if ((i < NG || (G_ITEMS >> j & 1)) && (j != 10 || St.ss_feature) &&
            (!Item[j].arg || Item[j].arg != cid))
            item(p, Item[j].name, j);
    if (sel < 0 || [p indexOfItemWithTag:sel] < 0) {   /* current action has no regular item */
        if (a->type != ML_ACT_KEY) {
            if (sel >= 0) strcpy(t, Item[sel].name); else ml_action_format(a, t, sizeof t);
        } else {                                         /* "Keystroke: ⌃⌥⇧⌘X" */
            o = stpcpy(t, (a->mods & ML_MOD_FN) && !k ? "Keystroke: fn " : "Keystroke: ");
            for (int j = 0; j < 4; j++)
                if (a->mods & Mod[j].m) o = stpcpy(o, Mod[j].s);
            stpcpy(o, a->label[0] ? a->label : k ? k : "?");
        }
        sel = 99;
        item(p, t, sel);
    }
    item(p, "Record keystroke\xE2\x80\xA6", 100);
    [p selectItemWithTag:sel];
}

static void place(U id v, CGFloat x, CGFloat w, CGFloat rowh, CGFloat top)
{
    CGFloat h = [v intrinsicContentSize].height;
    if (h <= 0 || h > rowh) h = rowh;
    [v setFrame:NSMakeRect(x, Hgt - top - rowh + (rowh - h) / 2, w, h)];
}

/* Fixed frames, top-down; hidden permission rows take no space. */
static void layout(void)
{
    int k = ShowPerm[0] + ShowPerm[1], p = 57 + 42 * k;
    CGFloat rw = [V[V_RESTORE] intrinsicContentSize].width, base[4] = { 0, 0, p, p + 236 + 30 * NB };
    Hgt = 549 + 42 * k + 30 * NB;
    [W setContentSize:NSMakeSize(440, Hgt)];
    for (int i = 0; i < NV; i++) {
        int r = (i - V_PL0) / 2, g = VT[i].g;
        if (g == 1 && !ShowPerm[r]) continue;
        place(V[i], VT[i].x ? VT[i].x : 420 - rw, VT[i].w ? VT[i].w : VT[i].x ? 392 - rw : rw, VT[i].h,
              base[g] + VT[i].y + (g == 1 && r && ShowPerm[0]) * 42);
    }
    for (int i = 0; i < NB + ML_G_COUNT; i++) {   /* button rows, then (after a heading) gestures */
        int r = i < NB ? i : NG + i - NB, top = p + 236 + 30 * i + 30 * (i >= NB);
        place(L[r], 20, 156, 28, top);
        place(P[r], 180, 240, 28, top);
    }
}

/* Rebuild the button rows if the set of CIDs changed. Returns 1 if it did. */
static int button_rows(void)
{
    uint16_t want[ML_MAX_BUTTONS];
    int n = Conn ? St.nbuttons : Cfg.nbuttons;
    char b[18];
    if (n > ML_MAX_BUTTONS) n = ML_MAX_BUTTONS;
    for (int i = 0; i < n; i++) want[i] = Conn ? St.buttons[i] : Cfg.buttons[i].cid;
    if (n == NB && !memcmp(want, Cid, n * sizeof *want)) return 0;
    for (int i = 0; i < NB; i++) [L[i] removeFromSuperview];
    for (int i = 0; i < NB; i++) [P[i] removeFromSuperview];
    NB = n;
    memcpy(Cid, want, n * sizeof *want);
    for (int i = 0; i < n; i++) {
        snprintf(b, sizeof b, "Button 0x%04X", Cid[i]);
        for (unsigned j = 0; j < sizeof BName / sizeof *BName; j++)
            if (BName[j].cid == Cid[i]) strcpy(b, BName[j].s);
        popup_row(i, b);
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
    [V[s + 1] setStringValue:[C(NSString) stringWithFormat:@"%d", ival(s)]];   /* its value label */
}

/* Section 7.4 "initial values": config if present and not keep, else device, else default. */
static void values(void)
{
    int has = St.dpi_max > 0;
    [V[V_SDPI] setMinValue:has ? St.dpi_min : 200];
    [V[V_SDPI] setMaxValue:has ? St.dpi_max : 8000];
    set_slider(V_SDPI, snap(Cfg.dpi ? Cfg.dpi : St.dpi ? St.dpi : 1000));
    [V[V_PWHEEL] selectItemWithTag:Cfg.wheel_mode ? Cfg.wheel_mode :
                                   St.wheel_mode ? St.wheel_mode : ML_WHEEL_SMART];
    set_slider(V_SSS, Loaded && Cfg.wheel_mode ? Cfg.ss_threshold :
                      St.ss_threshold ? St.ss_threshold : Cfg.ss_threshold);
    set_slider(V_STQ, Cfg.wheel_torque ? Cfg.wheel_torque : St.wheel_torque ? St.wheel_torque : 50);
    set_on(V_INV, Cfg.wheel_invert >= 0 ? Cfg.wheel_invert : Conn && St.wheel_invert);
    memset(Act, 0, sizeof Act);
    memcpy(&Act[NG], Cfg.gesture, sizeof Cfg.gesture);
    for (int i = 0; i < NB; i++)
        for (int j = 0; j < Cfg.nbuttons; j++)
            if (Cfg.buttons[j].cid == Cid[i]) Act[i] = Cfg.buttons[j].act;
    for (int i = 0; i < NP; i++)
        if (i < NB || i >= NG) fill(i);
}

static void states(void)
{
    int wheel = Conn && St.ss_feature, mode = wheel_sel(), gest = 0;
    en(V[V_SDPI], V[V_LDPI], V[V_VDPI], Conn && St.dpi_max > 0);
    en(V[V_PWHEEL], V[V_LWHEEL], nil, wheel);
    en(V[V_SSS], V[V_LSS], V[V_VSS], wheel && mode == ML_WHEEL_SMART);
    en(V[V_STQ], V[V_LTQ], V[V_VTQ], Conn && St.torque_cap && mode != ML_WHEEL_FREE);
    en(V[V_INV], nil, nil, Conn && St.invert_cap);
    for (int i = 0; i < NB; i++) gest |= Act[i].type == ML_ACT_GESTURE;
    for (int i = 0; i < NP; i++)
        if (i < NB || i >= NG) en(P[i], L[i], nil, Conn && (i < NB || gest));
}

/* Rows 3 and 4 plus the 1 s re-check timer (section 7.5). Returns 1 if Input Monitoring just
   flipped to granted. The daemon's own answer wins: a process that was running when the grant
   was made can keep seeing "denied", so a fresh daemon reporting perm_input=1 is reliable. */
static int perms(void)
{
    int want[2] = {
        !G.perm_input && IOHIDCheckAccess(kIOHIDRequestTypeListenEvent) != kIOHIDAccessTypeGranted,
        ml_config_needs_post(&Cfg) &&
        IOHIDCheckAccess(kIOHIDRequestTypePostEvent) != kIOHIDAccessTypeGranted };
    int flipped = ShowPerm[0] && !want[0], changed = 0;
    for (int i = 0; i < 2; i++) {
        changed |= want[i] != ShowPerm[i];
        ShowPerm[i] = want[i];
        [V[V_PL0 + 2 * i] setHidden:!want[i]];
        [V[V_PB0 + 2 * i] setHidden:!want[i]];
    }
    if (changed) layout();
    if ((want[0] || want[1]) && !Tick)
        Tick = [C(NSTimer) scheduledTimerWithTimeInterval:1 target:D selector:@selector(tick) userInfo:nil
                                                  repeats:YES];
    if (!want[0] && !want[1]) {
        [Tick invalidate];
        Tick = nil;
    }
    return flipped;
}

/* Everything from G (section 11.5): keep the selected id, else select the first mouse; picker,
   header, button rows, values, states, layout (first time or new rows), permission rows. */
static void update(void)
{
    U id p = V[V_DEV];
    int n, k = -1, run, rebuilt;
    char b[64] = "";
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
    run = running();
    Conn = run && St.connected;
    [V[V_NAME] setStringValue:S(!run ? "Background service is not running" :
                                !St.connected ? "No mouse connected" : St.name)];
    if (Conn && St.battery >= 0)
        snprintf(b, sizeof b, "Battery %d%%%s", St.battery, St.charging ? " \xC2\xB7 charging" : "");
    [V[V_BATT] setStringValue:S(b)];
    rebuilt = button_rows();
    values();
    states();
    if (rebuilt || !Hgt) layout();
    perms();
}

/* Save the controls (or the defaults, section 7.4) as the selected mouse's config and tell the
   daemon (section 11.5). Its autostart and menubar lines only count in the global file. */
static void save(int defaults)
{
    ml_config c = Cfg;
    if (defaults) {
        c.dpi = Conn ? St.dpi_default : 0;
        c.wheel_mode = ML_WHEEL_SMART;
        c.ss_threshold = 12;
        c.wheel_torque = c.wheel_invert = 0;
        memset(c.buttons, 0, sizeof c.buttons);
        memset(Act, 0, sizeof Act);
        for (int g = NG; g < NP; g++) Act[g].type = ML_ACT_NONE;
    } else if (Conn) {
        c.dpi = St.dpi_max > 0 ? ival(V_SDPI) : 0;
        c.wheel_mode = St.ss_feature ? wheel_sel() : ML_WHEEL_KEEP;
        c.ss_threshold = ival(V_SSS);
        c.wheel_torque = St.torque_cap ? ival(V_STQ) : 0;
        c.wheel_invert = St.invert_cap ? on(V_INV) : -1;
    }
    c.nbuttons = NB;
    for (int i = 0; i < NB; i++) c.buttons[i].cid = Cid[i];
    for (int i = 0; i < NB; i++) c.buttons[i].act = Act[i];
    memcpy(c.gesture, &Act[NG], sizeof c.gesture);
    c.autostart = on(V_AUTO);
    c.menubar = on(V_BAR);
    Cfg = c;
    Loaded = 1;
    ml_config_save(sid(), &c);
    ml_notify(ML_NOTE_RELOAD);
    states();
    perms();
}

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
    int vk = [e keyCode], n, bad;
    uint32_t m = (uint32_t)[e modifierFlags] &
                 (ML_MOD_SHIFT | ML_MOD_CTRL | ML_MOD_ALT | ML_MOD_CMD | ML_MOD_FN);
    ml_action *a = &Act[RecIdx];
    const char *k = key_name(vk);
    const unsigned char *u;
    if (vk > 127) return;
    if (vk < 96) m &= ~ML_MOD_FN;                     /* fn kept only for 96..126 */
    if (vk != 53 || m) {                              /* Escape alone aborts */
        memset(a, 0, sizeof *a);
        a->type = ML_ACT_KEY;
        a->arg = (uint16_t)vk;
        a->mods = m;
        if (k) {
            strcpy(a->label, k);
        } else {
            u = (const unsigned char *)[[[e charactersIgnoringModifiers] uppercaseString] UTF8String];
            n = u ? (int)strlen((const char *)u) : 0;
            bad = !n;
            if (n > 11)
                for (n = 11; n > 0 && (u[n] & 0xC0) == 0x80; n--) ;             /* char boundary */
            for (int j = 0; j < n; j++) {
                a->label[j] = u[j] == ':' ? ';' : (char)u[j];
                bad |= u[j] < 0x20 || u[j] == 0x7F ||                         /* control chars */
                       (u[j] == 0xEF && u[j + 1] >= 0x9C && u[j + 1] <= 0xA3);   /* U+F700..U+F8FF */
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
    Mon = [C(NSEvent) addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown handler:^NSEvent *(NSEvent *e) {
        rec_key(e);
        return nil;
    }];
    [Alert beginSheetModalForWindow:W completionHandler:^(NSModalResponse r) {
        [C(NSEvent) removeMonitor:Mon];
        Mon = nil;
        Alert = nil;
        fill(RecIdx);                     /* restores the previous selection when aborted */
        if (Recorded) save(0);
    }];
}

static void status_note(CFNotificationCenterRef c, void *o, CFNotificationName n, const void *obj,
                        CFDictionaryRef u)
{
    /* Deferred to the default run-loop mode: never runs while a slider or menu is tracking. */
    [D performSelector:@selector(refresh) withObject:nil afterDelay:0];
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
    if (!lines(m, 1)) mi(m, running() ? "No mouse connected" : "Background service is not running", 0);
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
    update();
}
- (void)tick
{
    /* While Input Monitoring looks missing, restart the daemon every 2 s: only a fresh process
       is sure to see a new grant. Its status notification then hides the row via refresh. */
    static int n;
    int flipped = perms();
    if (!G.perm_input && (flipped || (ShowPerm[0] && (++n & 1) == 0))) lctl("kickstart", "-k", Svc[0]);
}
- (void)act:(id)c
{
    int t = (int)[c tag], i = t & 31, v;
    ml_config g;
    switch (t >> 5) {
    case A_SLIDE:
        set_slider(i, i == V_SDPI ? snap([c intValue]) : [c intValue]);
        break;
    case A_PICK:
        t = (int)[[c selectedItem] tag];
        if (t == 100) {
            rec_start(i);
            return;
        }
        if (t < 99) Act[i] = (ml_action){ .type = Item[t].type, .arg = Item[t].arg };
        fill(i);
        break;
    case A_GRANT:
        IOHIDRequestAccess(i ? kIOHIDRequestTypePostEvent : kIOHIDRequestTypeListenEvent);
        [[C(NSWorkspace) sharedWorkspace] openURL:[C(NSURL) URLWithString:i ?
            @"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility" :
            @"x-apple.systempreferences:com.apple.preference.security?Privacy_ListenEvent"]];
        perms();
        return;
    case A_RESTORE:
        if ([alert(@"Restore default settings?", @"Restore Defaults") runModal] == NSAlertFirstButtonReturn) {
            save(1);
            values();
            states();
        }
        return;
    case A_DEV:                       /* select a mouse: reload everything, write nothing */
        strcpy(Sel, G.devices[[[c selectedItem] tag]]);
        load_cfg();
        [self refresh];
        return;
    case A_AUTO:                      /* only the global config (sections 11.5, 12.3); i = agent */
        v = [c state] == NSControlStateValueOn;
        ml_config_load(NULL, &g);
        *(i ? &g.menubar : &g.autostart) = v;
        ml_config_save(NULL, &g);
        if (v) {
            agent_up(i);
        } else {                      /* unlink first: booting out the menu bar agent ends us */
            unlink(Plist[i]);
            lctl("bootout", Svc[i], NULL);
        }
        if (Bar) exit(0);             /* "Hide Menu Bar Icon": the bootout has normally ended us */
        return;
    case A_OPEN:
        open_settings();
        return;
    }
    save(0);
}
@end

static void menu(U NSMenu *bar, U NSString *title, U NSString *item, SEL a, U NSString *key)
{
    NSMenu *m = [[C(NSMenu) alloc] initWithTitle:title];
    [m addItemWithTitle:item action:a keyEquivalent:key];
    [[bar addItemWithTitle:title action:NULL keyEquivalent:@""] setSubmenu:m];
}

static int app_main(int icon)
{
    static const char *const gname[ML_G_COUNT] = { "Tap", "Move up", "Move down", "Move left", "Move right" };
    if (!dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW)) return 1;
    @autoreleasepool {
        U NSApplication *app = [C(NSApplication) sharedApplication];
        NSMenu *m = [[C(NSMenu) alloc] initWithTitle:@""];   /* status menu or main menu */
        paths();
        D = [MXUI new];
        [app setDelegate:(id)D];
        if (icon) {                      /* section 12.1: accessory app owning one status item */
            signal(SIGCHLD, SIG_IGN);    /* settings children never become zombies */
            [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
            Bar = [[C(NSStatusBar) systemStatusBar] statusItemWithLength:NSSquareStatusItemLength];
            [[Bar button] setImage:[C(NSImage) imageWithSystemSymbolName:@"computermouse"
                                                accessibilityDescription:@"Mouselet"]];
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
        menu(m, @"Mouselet", @"Quit Mouselet", @selector(terminate:), @"q");
        menu(m, @"File", @"Close Window", @selector(performClose:), @"w");
        [app setMainMenu:m];
        W = [[C(NSWindow) alloc] initWithContentRect:NSMakeRect(0, 0, 440, 560)
                                           styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                     NSWindowStyleMaskMiniaturizable
                                             backing:NSBackingStoreBuffered defer:YES];
        [W setReleasedWhenClosed:NO];
        [W setTitle:@"Mouselet"];
        for (int i = 0; i < NV; i++) V[i] = mk(VT[i].kind, VT[i].act, VT[i].tag, VT[i].text);
        for (int i = 0; i < NV; i++) [V[i] setHidden:VT[i].g == 1];
        [V[V_NAME] setFont:[C(NSFont) boldSystemFontOfSize:15]];
        [V[V_BATT] setTextColor:[C(NSColor) secondaryLabelColor]];
        [V[V_SSS] setMaxValue:50];
        set_on(V_AUTO, Cfg.autostart);
        set_on(V_BAR, Cfg.menubar);
        item(V[V_PWHEEL], "SmartShift (automatic)", ML_WHEEL_SMART);
        item(V[V_PWHEEL], "Ratchet", ML_WHEEL_RATCHET);
        item(V[V_PWHEEL], "Free spin", ML_WHEEL_FREE);
        for (int g = 0; g < ML_G_COUNT; g++) popup_row(NG + g, gname[g]);
        update();                        /* also 3. Input Monitoring, 4. Accessibility */
        CFNotificationCenterAddObserver(CFNotificationCenterGetDarwinNotifyCenter(), NULL, status_note,
                                        CFSTR(ML_NOTE_STATUS), NULL,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
        [app run];
    }
    return 0;
}

int ui_main(void) { return app_main(0); }
int menubar_main(void) { return app_main(1); }
