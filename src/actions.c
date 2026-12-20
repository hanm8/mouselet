/* actions.c - daemon-side button actions (DESIGN.md section 6). ApplicationServices is dlopen'ed on
   first use and every symbol is optional. `act` is the label-less action daemon.c keeps per button
   (section 11.4); it must match the struct there. */
#include "mouselet.h"
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdbool.h>

typedef struct { uint8_t type; uint16_t arg; uint32_t mods; } act;

enum { DOCK, HOTKEY, MKSRC, KEV, SETF, POST, TAP, TAPON, GETI, SETI, GETD, SETD, NSYM };
static const char names[NSYM][28] = { "CoreDockSendNotification", "CGSGetSymbolicHotKeyValue",
    "CGEventSourceCreate", "CGEventCreateKeyboardEvent", "CGEventSetFlags", "CGEventPost", "CGEventTapCreate",
    "CGEventTapEnable", "CGEventGetIntegerValueField", "CGEventSetIntegerValueField",
    "CGEventGetDoubleValueField", "CGEventSetDoubleValueField" };
static void *fn[NSYM], *src;

static void load(void)
{
    static int loaded;
    if (loaded) return;
    void *h = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices",
                     RTLD_LAZY);
    loaded = 1;
    for (int k = 0; h && k < NSYM; k++) fn[k] = dlsym(h, names[k]);
}

/* Key down + key up at the HID event tap. Silently does nothing without Accessibility. */
static void post_key(uint16_t vk, uint32_t flags)
{
    void *(*mksrc)(int) = fn[MKSRC], *(*kev)(void *, uint16_t, bool) = fn[KEV];
    void (*setf)(void *, uint64_t) = fn[SETF], (*post)(int, void *) = fn[POST];
    if (!kev || !setf || !post) return;
    if (!src && mksrc) src = mksrc(1);   /* kCGEventSourceStateHIDSystemState */
    for (int down = 1; down >= 0; down--) {
        void *ev = kev(src, vk, down);
        if (!ev) continue;
        setf(ev, flags);
        post(0, ev);   /* kCGHIDEventTap */
        CFRelease(ev);
    }
}

void ml_action_run(const act *a)
{
    /* For MISSION_CONTROL..DESKTOP_RIGHT: the Dock notification (first three only), else the user's
       binding of symbolic hotkey `hk`, else the default key vk + flags. */
    static const struct { uint8_t hk, vk; uint32_t flags; } T[] = { { 32, 126, 0x840000 },
        { 33, 125, 0x840000 }, { 36, 103, 0x800000 }, { 79, 123, 0x840000 }, { 81, 124, 0x840000 } };
    const CFStringRef note[] = { CFSTR("com.apple.expose.awake"), CFSTR("com.apple.expose.front.awake"),
                                 CFSTR("com.apple.showdesktop.awake") };
    unsigned i = a->type - ML_ACT_MISSION_CONTROL;
    uint16_t ke = 0, vk = 0xFFFF;
    uint32_t m = 0;
    load();
    int (*dock)(CFStringRef, int) = fn[DOCK], (*hot)(int, uint16_t *, uint16_t *, uint32_t *) = fn[HOTKEY];
    if (a->type == ML_ACT_KEY) {
        post_key(a->arg, a->mods);
    } else if (i < 3 && dock) {
        dock(note[i], 0);
    } else if (i < 5) {
        int own = hot && hot(T[i].hk, &ke, &vk, &m) == 0 && vk != 0xFFFF;
        post_key(own ? vk : T[i].vk, own ? m : T[i].flags);
    }
}

/* HSCROLL. A scroll-wheel event tap, made on the first press and enabled only while the button is held,
   moves vertical wheel deltas to the horizontal axis (as Shift+wheel does). A disabled tap costs nothing.
   Needs Accessibility; without it CGEventTapCreate fails and the press does nothing. */
static void *tap;
static int hs_on;

static void *hs_cb(void *proxy, uint32_t type, void *ev, void *ctx)
{
    static const uint32_t f[3][2] = { { 11, 12 }, { 93, 94 }, { 96, 97 } };   /* delta, fixed-pt, point */
    int64_t (*geti)(void *, uint32_t) = fn[GETI];
    void (*seti)(void *, uint32_t, int64_t) = fn[SETI];
    double (*getd)(void *, uint32_t) = fn[GETD];
    void (*setd)(void *, uint32_t, double) = fn[SETD];
    void (*on)(void *, bool) = fn[TAPON];
    if (type >= 0xFFFFFFFEu) {   /* kCGEventTapDisabledByTimeout / ByUserInput */
        if (hs_on) on(tap, true);
        return ev;
    }
    for (int k = 0; k < 3; k++) {
        if (k == 1) {
            setd(ev, f[k][1], getd(ev, f[k][0]));
            setd(ev, f[k][0], 0);
        } else {
            seti(ev, f[k][1], geti(ev, f[k][0]));
            seti(ev, f[k][0], 0);
        }
    }
    return ev;
}

void ml_hscroll(int on)
{
    load();
    void *(*mk)(uint32_t, uint32_t, uint32_t, uint64_t, void *, void *) = fn[TAP];
    void (*en)(void *, bool) = fn[TAPON];
    if (on && !tap && mk && en && fn[GETI] && fn[SETI] && fn[GETD] && fn[SETD]) {
        tap = mk(1, 0, 0, 1ull << 22, (void *)hs_cb, 0);   /* session tap, head, default, scroll wheel */
        if (tap) {
            CFRunLoopSourceRef s = CFMachPortCreateRunLoopSource(0, tap, 0);
            CFRunLoopAddSource(CFRunLoopGetCurrent(), s, kCFRunLoopCommonModes);
            CFRelease(s);
        }
    }
    hs_on = on && tap;
    if (tap) en(tap, hs_on);
}
