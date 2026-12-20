/* actions.c - daemon-side button actions (DESIGN.md section 6). ApplicationServices is dlopen'ed on
   first use and every symbol is optional. `act` is the label-less action daemon.c keeps per button
   (section 11.4); it must match the struct there. */
#include "mouselet.h"
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdbool.h>

typedef struct { uint8_t type; uint16_t arg; uint32_t mods; } act;

enum { DOCK, HOTKEY, MKSRC, KEV, SETF, POST, NSYM };
static const char names[NSYM][28] = { "CoreDockSendNotification", "CGSGetSymbolicHotKeyValue",
    "CGEventSourceCreate", "CGEventCreateKeyboardEvent", "CGEventSetFlags", "CGEventPost" };
static void *fn[NSYM], *src;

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
    static int loaded;
    unsigned i = a->type - ML_ACT_MISSION_CONTROL;
    uint16_t ke = 0, vk = 0xFFFF;
    uint32_t m = 0;
    if (!loaded) {
        void *h = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices",
                         RTLD_LAZY);
        loaded = 1;
        for (int k = 0; h && k < NSYM; k++) fn[k] = dlsym(h, names[k]);
    }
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
