/* actions.c - daemon-side button actions (DESIGN.md section 6).
   ApplicationServices is dlopen'ed on first use; every symbol is optional.
   ml_action_run takes a compact action without the label (daemon.c keeps one per button per
   mouse, DESIGN.md section 11.4); the struct must match the one in daemon.c. */
#include "mouselet.h"
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdbool.h>

typedef struct { uint8_t type; uint16_t arg; uint32_t mods; } act;
void ml_action_run(const act *a);

typedef int   (*dock_fn)(CFStringRef, int);
typedef int   (*hotkey_fn)(int, uint16_t *, uint16_t *, uint32_t *);
typedef void *(*src_fn)(int);
typedef void *(*kev_fn)(void *, uint16_t, bool);
typedef void  (*setf_fn)(void *, uint64_t);
typedef void  (*post_fn)(int, void *);

static struct {
    int       loaded;
    dock_fn   dock;
    hotkey_fn hotkey;
    src_fn    mksrc;
    kev_fn    kev;
    setf_fn   setf;
    post_fn   post;
    void     *src;
} A;

static void load(void)
{
    void *h;
    if (A.loaded)
        return;
    A.loaded = 1;
    h = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY);
    if (!h)
        return;
    A.dock   = (dock_fn)dlsym(h, "CoreDockSendNotification");
    A.hotkey = (hotkey_fn)dlsym(h, "CGSGetSymbolicHotKeyValue");
    A.mksrc  = (src_fn)dlsym(h, "CGEventSourceCreate");
    A.kev    = (kev_fn)dlsym(h, "CGEventCreateKeyboardEvent");
    A.setf   = (setf_fn)dlsym(h, "CGEventSetFlags");
    A.post   = (post_fn)dlsym(h, "CGEventPost");
}

/* Key down + key up at the HID event tap. Silently does nothing without Accessibility. */
static void post_key(uint16_t vk, uint32_t flags)
{
    int down;
    if (!A.kev || !A.setf || !A.post)
        return;
    if (!A.src && A.mksrc)
        A.src = A.mksrc(1 /* kCGEventSourceStateHIDSystemState */);
    for (down = 1; down >= 0; down--) {
        void *ev = A.kev(A.src, vk, down);
        if (!ev)
            continue;
        A.setf(ev, flags);
        A.post(0 /* kCGHIDEventTap */, ev);
        CFRelease(ev);
    }
}

/* Post the user's binding of a symbolic hotkey, or the given default. */
static void post_hotkey(int id, uint16_t vk, uint32_t flags)
{
    uint16_t ke = 0, v = 0xFFFF;
    uint32_t m = 0;
    if (A.hotkey && A.hotkey(id, &ke, &v, &m) == 0 && v != 0xFFFF) {
        vk = v;
        flags = m;
    }
    post_key(vk, flags);
}

static void dock(CFStringRef note, int hk, uint16_t vk, uint32_t flags)
{
    if (A.dock)
        A.dock(note, 0);
    else
        post_hotkey(hk, vk, flags);
}

void ml_action_run(const act *a)
{
    load();
    switch (a->type) {
    case ML_ACT_MISSION_CONTROL: dock(CFSTR("com.apple.expose.awake"),       32, 126, 0x840000); break;
    case ML_ACT_APP_EXPOSE:      dock(CFSTR("com.apple.expose.front.awake"), 33, 125, 0x840000); break;
    case ML_ACT_SHOW_DESKTOP:    dock(CFSTR("com.apple.showdesktop.awake"),  36, 103, 0x800000); break;
    case ML_ACT_DESKTOP_LEFT:    post_hotkey(79, 123, 0x840000); break;
    case ML_ACT_DESKTOP_RIGHT:   post_hotkey(81, 124, 0x840000); break;
    case ML_ACT_KEY:             post_key(a->arg, a->mods); break;
    default: break;
    }
}
