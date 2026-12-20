# Mouselet — design spec

A tiny Logitech Options+ replacement for macOS. One arm64 Mach-O, about 35–55 KB, that is both the background
daemon and the settings window.

Legend used throughout: **[M]** = measured on this machine (macOS 27.2.1, arm64, MX Anywhere 3S over BLE) on
2026-12-20. **[I]** = inferred from documentation, source knowledge or other projects; not tested here.

---

## 1. Architecture

### 1.1 Decision

**One executable, two modes.** `Mouselet.app/Contents/MacOS/Mouselet` is the bundle's main executable.

| Invocation | Mode | Loads | Lifetime |
|---|---|---|---|
| `Mouselet --daemon` (from launchd LaunchAgent) | daemon | CoreFoundation + IOKit only. ApplicationServices is `dlopen`ed on the first action that needs it | always |
| `Mouselet` (double-click / Spotlight / `open`) | settings UI | `dlopen`s AppKit at startup, then builds the window in code | until window closes |

The daemon is plain C99. The UI is one Objective-C file that **does not link AppKit**: every AppKit class is
looked up with `objc_getClass`, so nothing in the binary's load commands pulls AppKit in. The UI talks to the
daemon only through two text files and two Darwin notifications.

### 1.2 Why this instead of "C daemon + separate AppKit app"

| Option | Disk (signed) | Daemon footprint | Notes |
|---|---|---|---|
| **A. One binary, AppKit `dlopen`ed in UI mode (chosen)** | **34,576 B** ad-hoc floor **[M]** | **1.65–1.86 MB** **[M]** | one TCC identity for both modes |
| B. Two binaries (C daemon + ObjC UI) | ≥ 69 KB (2 × 34.5 KB floor) **[M]** | 1.86 MB | daemon is a helper → TCC lists a bare executable; UI cannot check the daemon's permission |
| C. One binary linking AppKit normally | 34.5 KB | 2.03 MB (+176 KB dirty, +1.4 MB RSS) **[M]** | simplest code, but daemon pays for AppKit forever |
| D. Menu-bar item | — | ~19 MB while alive **[M]** (AppKit process) | an always-on AppKit process violates goal 2 |

Measurements behind the table **[M]**:

- Any arm64 Mach-O has a 16 KB `__TEXT` + 16 KB data segment + `__LINKEDIT`; the smallest signed executable is
  34.5 KB. 4 KB segment alignment (`-segalign 0x1000`) links to 14 KB but the kernel kills it (exit 137).
- With `-Wl,-no_data_const`, Objective-C metadata, GOT and CFStrings share one 16 KB data segment, so the
  ObjC UI costs no extra segment: prototype with daemon stub + AppKit window = 34,576 B. Without that flag it
  is 51,024 B.
- Idle daemon, `phys_footprint`: CF+IOKit 1,856 KB; + ApplicationServices linked 2,016 KB; + AppKit linked
  2,032 KB. Process launch to run loop ≈ 4–5 ms in all variants (fork/exec dominated). One thread.
- UI prototype: `dlopen(AppKit)` → `applicationDidFinishLaunching` in 126–145 ms, 19 MB footprint, only while
  the window is open.

The decisive non-size argument: macOS attributes TCC grants to an app bundle when the requesting process is
the bundle's **main executable** (tccd log on this machine: `BUNDLE_ATTRIBUTION: … is main executable for
candidateBundle(…)` **[M]** for another app). With one executable, the daemon and the UI are the same code
identity, so (a) Privacy settings show one "Mouselet" entry, (b) the UI can call `IOHIDCheckAccess` and get the
answer that applies to the daemon, (c) the foreground UI does the permission prompting rather than an
invisible agent. **[I]** for our own bundle — not tested, because it would raise permission prompts.

### 1.3 Scope

In: one BLE-direct Logitech HID++ 2.0 mouse (device index `0xFF`); DPI; SmartShift / wheel mode; ratchet
force; hardware scroll inversion; button remap / diversion / gestures; battery; autostart.

Out (v1): Bolt/Unifying receivers (different device index and topology), keyboards, per-app profiles, media
keys, smooth-scroll synthesis, more than one mouse at a time, menu-bar item, app icon.

---

## 2. Probe results (this mouse)

Probe source: a throwaway `probe.c` kept outside this repository (read-only by default; `w`, `r`, `s`
arguments run set-and-restore tests). The device was left in its original state: DPI 1000, wheel mode `0x00`,
SmartShift `02 0c 32`, no control diverted.

### 2.1 Access / permission **[M]**

- Without Input Monitoring: `IOHIDManagerOpen` = `0xE00002E2` (`kIOReturnNotPermitted`), the device still
  enumerates (1 match), `IOHIDDeviceOpen` = `0xE00002E2`, `IOHIDDeviceSetReport` = `0xE00002CD` (not open).
  System log: `TCC deny IOHIDDeviceOpen`. `IOHIDCheckAccess(kIOHIDRequestTypeListenEvent)` returned 2
  (unknown) before the first attempt and 1 (denied) after it.
- The required permission is **Input Monitoring** (`kTCCServiceListenEvent`). The request was attributed to
  the *responsible* process of the shell (the app hosting the terminal session), not to the probe binary.
- After Input Monitoring was granted to that app during the session: both opens return 0 and everything below
  was read.
- Reason it is needed even though we only use the vendor collection: this mouse exposes a single IOHIDDevice
  with usage pairs (1,2), (1,1), (0xFF43,0x0202); there is no separate vendor-only device.

### 2.2 Device **[M]**

- HID++ protocol 4.5 (ping reply `04 05`). Device type 3 (mouse). Name `MX Anywhere 3S`.
- VendorID 0x046D, ProductID 0xB037, Transport `Bluetooth Low Energy`, `PrimaryUsagePage` 1, `PrimaryUsage` 2.
- Report descriptor: report ID 2 = mouse (16 buttons, X/Y 12-bit, wheel 8-bit, AC-pan 8-bit); report ID 0x11
  = 19 bytes in + 19 bytes out, usage 0xFF43:0x0202. There is no short (0x10) report and no feature report.
- HID++ round trip: median 15 ms, min 13.6 ms, max 300 ms (first request after the link was idle), n = 82.

### 2.3 Feature table (via 0x0001) **[M]**

| Idx | Feature | Ver | Name | Used |
|---|---|---|---|---|
| 0x00 | 0x0000 | 2 | IRoot | yes |
| 0x01 | 0x0001 | 2 | IFeatureSet | no |
| 0x02 | 0x0003 | 4 | Device FW info | no |
| 0x03 | 0x0005 | 0 | Device name/type | no (name comes from IOKit) |
| 0x04 | 0x1D4B | 0 | Wireless device status (event only; fn 0 → error 7) | yes (event) |
| 0x05 | 0x0020 | 0 | Config change | no |
| 0x06 | 0x0021 | 1 | Crypto ID | no |
| 0x07 | 0x0007 | 0 | Friendly name | no |
| 0x08 | 0x0011 | 0 | — | no |
| 0x09 | 0x1004 | 3 | Unified battery | yes |
| 0x0A | 0x1B04 | 5 | Reprog controls v4 | yes |
| 0x0B | 0x1814 | 1 | Change host (3 hosts, current 0) | no |
| 0x0C | 0x1815 | 2 | Hosts info | no |
| 0x0D | 0x2250 | 1 | XY stats | no |
| 0x0E | 0x2201 | 2 | Adjustable DPI | yes |
| 0x0F | 0x2111 | 0 | SmartShift enhanced | yes |
| 0x10 | 0x2121 | 1 | Hi-res wheel | yes |
| 0x11 | 0x2251 | 0 | Wheel stats | no |
| 0x12 | 0x00C3 | 0 | DFU | no |
| 0x13–0x23 | 0x1802 0x1803 0x1807 0x1816 0x1805 0x1830 0x1891 0x18A1 0x1E00 0x1E02 0x1602 0x1EB0 0x1861 0x9300 0x9001 0x1E22 0x9205 | | internal / hidden | no |

Feature count reported by 0x0001 = 35 (indices 0x00–0x23). **Indices are informational; the daemon always
resolves them at connect with IRoot.** Not present: 0x1000, 0x2110, 0x2202, 0x2150, 0x8100.

### 2.4 Controls (0x1B04) **[M]**

| CID | TID | flags | group | gmask | flags2 | Meaning | Divertable | Remappable | rawXY |
|---|---|---|---|---|---|---|---|---|---|
| 0x0050 | 0x0038 | 0x01 | 1 | 0x01 | 0x04 | Left click | no | no | no |
| 0x0051 | 0x0039 | 0x01 | 1 | 0x01 | 0x04 | Right click | no | no | no |
| 0x0052 | 0x003A | 0x31 | 2 | 0x03 | 0x05 | Middle click | yes | yes | yes |
| 0x0053 | 0x003C | 0x31 | 2 | 0x03 | 0x0D | Back | yes | yes | yes |
| 0x0056 | 0x003E | 0x31 | 2 | 0x03 | 0x0D | Forward | yes | yes | yes |
| 0x00C4 | 0x009D | 0x31 | 2 | 0x03 | 0x05 | Wheel-mode (SmartShift) button | yes | yes | yes |
| 0x00D7 | 0x00B4 | 0xA0 | 3 | 0x00 | 0x03 | Virtual gesture button | yes | no | forced |

All seven read back `flags 0x00, remap 0x0000` at rest.

Write tests, each restored immediately **[M]**:

- `setCidReporting(0x00C4, flags 0x03, remap 0)` → OK, reads back flags 0x01; `flags 0x02` → reads back 0x00.
- `setCidReporting(0x00C4, flags 0x00, remap 0x0052)` → OK, reads back remap 0x0052. A following
  `remap 0x0000` leaves it at 0x0052 (**0 = no change**). `remap 0x00C4` (own CID) restores default
  behaviour; it then reads back as 0x00C4 rather than 0x0000 — functionally identical.
- Diverting 0x0050 (not divertable) or CID 0x0123 (absent) → HID++ error 2 (invalid argument).

### 2.5 DPI (0x2201) **[M]**

- 1 sensor. `getSensorDpiList(0)` → `00 | 00 C8 | E0 32 | 1F 40 | 00 00` = **200 … 8000, step 50**.
- `getSensorDpi(0)` → `00 | 03 E8 | 03 E8` = current 1000, default 1000.
- `setSensorDpi(0, 1000)` → OK, echoes `00 03 E8`.

### 2.6 SmartShift (0x2111) **[M]**

- `getCapabilities` → `01 0A 3C 0E`: tunable torque supported, default auto-disengage 10, default torque 60,
  max force 14.
- `getRatchetControlMode` → `02 0C 32`: mode 2 (ratchet), auto-disengage 12, torque 50. (It read `01 …`
  earlier in the session; the user pressed the wheel-mode button in between — the native button toggles this
  field.)
- `set [2, 0xFF, 0]` → reply/readback `02 FF 32`; `set [0, 20, 0]` → `02 14 32`; `set [1, 0, 0]` → `01 14 32`.
  **A zero parameter leaves that field unchanged; the reply echoes the resulting state.**

### 2.7 Wheel (0x2121) **[M]**

- `getWheelCapability` → `0F 1C 18 14`: multiplier 15, flags 0x1C (bit 3 invert supported, bit 2 ratchet
  switch), 24 ratchets per rotation, diameter 20.
- `getWheelMode` → `00` (target HID, low resolution, not inverted).
- `setWheelMode(0x04)` → OK, reads back 0x04; restored to 0x00.
- Unsolicited event seen: `11 FF 10 10 01 …` = feature index 0x10, event 1 (ratchet switch), state 1.

### 2.8 Battery (0x1004) **[M]**

- `getCapabilities` → `0F 03`: levels critical/low/good/full, rechargeable, percentage supported.
- `getStatus` → `50 08 00 00`: **80 %**, level "full" (0x08), discharging, no external power.

---

## 3. Platform findings that shape the design

### 3.1 Input path: filtered `IOHIDQueue`, not the report callback **[M]**

`IOHIDDeviceRegisterInputReportCallback` delivers **every** report, including report ID 2 mouse movement. In a
90 s side-by-side run while the mouse was in use:

| Client | Callbacks | Context switches | CPU |
|---|---|---|---|
| Report callback | 1613 mouse reports + 5 HID++ | 2059 | 66.9 ms |
| Filtered queue (below) | 0 + HID++ only | 80 | 6.4 ms (startup) |

So the daemon must use its own `IOHIDQueue` holding exactly two elements of report ID 0x11:

- **data element**: type input (`kIOHIDElementTypeInput_Misc…Input_ScanCodes`, i.e. 1–4), usage page 0xFF43,
  report size 8, report count 19 (cookie 26 here). Its value is the 19 bytes after the report ID.
- **trigger element**: type `kIOHIDElementTypeInput_NULL` (5), usage `0xFFFFFFFF` (cookie 9 here). It yields
  one zero-length value for **every** 0x11 report.

Observed behaviour that the implementation must honour:

- The data element is enqueued only when its bytes **change**; identical consecutive reports produce no data
  value. `kIOHIDQueueOptionsTypeEnqueueAll` passed to `IOHIDQueueCreate` did not change this.
- The comparison is against kernel state that outlives our process, so the very first report can be
  "unchanged". Prime the cache with `IOHIDDeviceGetValue(dev, dataElement, &v)` before starting the queue
  (returns the last 19 bytes, no device I/O).
- For one report, the queue order is: data value (if changed), then trigger value, same timestamp.
- Therefore: on a data value → copy 19 bytes into `last[]`; on a trigger value → treat `last[]` as a newly
  arrived report. With this, 4 of 4 identical replies were received (0 of the repeats without it).
- Several clients can hold the device open at once and each sees all replies; filter by software ID.
- `IOHIDQueueScheduleWithRunLoop` called twice on one queue crashes (SIGTRAP). Schedule once in
  `kCFRunLoopCommonModes`.

Fallback when either element is not found: report callback (correct, more wakeups).

### 3.2 Wheel inversion and hi-res mode

- **Inversion (0x2121 mode bit 2): use it.** The device flips the sign in its normal HID reports; macOS needs
  no cooperation, and it affects this mouse only, unlike the system "natural scrolling" switch. Set/readback
  **[M]**; scroll feel with the bit set **[I]** (nobody was asked to scroll during the 1 s it was on).
- **Hi-res (bit 1): always 0.** The report descriptor has an 8-bit wheel and no Resolution Multiplier feature
  report **[M]**, so macOS cannot know the wheel became 15× finer and would scroll ~15× too fast **[I]**.
- **Target (bit 0): always 0.** Diverting the wheel to HID++ would require synthesising scroll events
  (wakeups on every notch, Accessibility needed). Out of scope.
- The daemon writes `0x04` or `0x00` — never anything else.

### 3.3 Mission Control, App Exposé, Show Desktop, desktops

| Action | Mechanism | Permission | Status |
|---|---|---|---|
| Mission Control | `CoreDockSendNotification(CFSTR("com.apple.expose.awake"), 0)` | none | **[M]** toggled on and off once, returned 0, process had no Accessibility |
| App Exposé | same, `"com.apple.expose.front.awake"` | none | **[I]** symbol identical, not fired |
| Show Desktop | same, `"com.apple.showdesktop.awake"` | none | **[I]** not fired |
| Desktop left / right | synthetic keystroke of symbolic hotkey 79 / 81 | Accessibility | hotkey lookup **[M]**, posting **[I]** |
| Arbitrary keystroke | `CGEventPost` | Accessibility | **[I]** |

- `CoreDockSendNotification` resolves from ApplicationServices (lives in HIServices) **[M]**. Private API.
- All `CGEvent*` symbols, `CGSGetSymbolicHotKeyValue` and `CGSIsSymbolicHotKeyEnabled` resolve from
  ApplicationServices (they live in SkyLight) **[M]**.
- `CGSGetSymbolicHotKeyValue` needs no permission. On this machine **[M]**: 32 Mission Control = vk 126 mods
  0x840000; 33 App Exposé = vk 125 mods 0x840000; 36 Show Desktop = vk 103 mods 0x800000; 79 = vk 123 mods
  0x840000; 81 = vk 124 mods 0x840000; all enabled. The mods value is already in `CGEventFlags` layout.
- There is no Launchpad on this OS (`/System/Applications/Launchpad.app` is absent **[M]**); no such action.

### 3.4 TCC

- **Input Monitoring** is mandatory (§2.1). **Accessibility** is needed only if the config contains a `key:`,
  `desktop_left` or `desktop_right` action. Everything else — DPI, wheel, inversion, battery, device-side
  button remap, Mission Control / Exposé / Show Desktop — works with Input Monitoring alone.
- Check and request with IOKit only: `IOHIDCheckAccess` / `IOHIDRequestAccess` with
  `kIOHIDRequestTypeListenEvent` and `kIOHIDRequestTypePostEvent` (`<IOKit/hidsystem/IOHIDLib.h>`). Return
  values of `IOHIDCheckAccess`: 0 granted, 1 denied, 2 unknown **[M]**.
- Ad-hoc signature → designated requirement is `cdhash H"…"` **[M]**, which changes on every rebuild, so TCC
  stops matching and the user must remove and re-add the app. A self-signed code-signing certificate gives
  `identifier "com.mouselet.Mouselet" and certificate leaf = H"…"` **[M]**, stable across rebuilds. `codesign`
  accepts such an identity even though `security find-identity -v` calls it invalid (untrusted) **[M]**, and
  the binary runs **[M]**. That TCC honours it is documented practice (yabai, skhd) **[I]**.
- Size cost of the certificate signature: default 52,608 B; with `--signature-size 4096` 38,704 B; with
  `--signature-size 2400` 37,008 B (vs 34,576 B ad-hoc) **[M]**.
- A daemon started from a terminal for debugging is attributed to the terminal app, not to Mouselet.

---

## 4. Files, names, IPC

| Thing | Value |
|---|---|
| Bundle ID | `com.mouselet.Mouselet` |
| LaunchAgent label | `com.mouselet.daemon` |
| LaunchAgent plist | `~/Library/LaunchAgents/com.mouselet.daemon.plist` |
| Data directory | `~/Library/Application Support/Mouselet/` (mode 0700, created by whoever writes first) |
| Config | `<dir>/config` — written by UI, read by daemon |
| Status | `<dir>/status` — written by daemon, read by UI |
| Lock | `<dir>/lock` — daemon holds `O_EXLOCK\|O_NONBLOCK`; a second daemon exits 0 |
| Notification UI → daemon | Darwin notification `com.mouselet.reload` |
| Notification daemon → UI | Darwin notification `com.mouselet.status` |

`$HOME` comes from `getenv("HOME")`, falling back to `getpwuid(getuid())->pw_dir`.

**IPC choice: Darwin notifications (`notify_post`) plus files.** Posting is one libSystem call; receiving is
`CFNotificationCenterGetDarwinNotifyCenter()` on the existing run loop — verified delivered to an idle CF
daemon with no extra thread **[M]**. Rejected: distributed notifications (needs `distnoted` session and
Foundation-level machinery for no benefit), signals (UI would need the pid and cannot carry a reply), XPC /
Mach service (code size).

Both files are written atomically: write `<name>.tmp` in the same directory, `rename()` over the target.

### 4.1 Config file

UTF-8 text, one `key=value` per line, no spaces around `=`, `#` starts a comment line, unknown keys ignored,
last occurrence wins, max line 127 bytes. A missing file or missing key means "do not touch that setting".

| Key | Values | Default when absent | Meaning |
|---|---|---|---|
| `dpi` | integer; daemon clamps to device range and rounds to nearest step | `0` (keep) | Sensor DPI |
| `wheel_mode` | `keep` \| `free` \| `ratchet` \| `smart` | `keep` | Free spin / always ratchet / SmartShift |
| `ss_threshold` | 1…50 | `12` | SmartShift auto-disengage; used only when `wheel_mode=smart` |
| `wheel_torque` | 0…100 | `0` (keep) | Ratchet force %, only if device reports tunable torque |
| `wheel_invert` | `-1` \| `0` \| `1` | `-1` (keep) | Hardware scroll inversion |
| `autostart` | `0` \| `1` | `1` | UI-only: `0` = user turned the LaunchAgent off; daemon ignores it |
| `button.<cid>` | action (below); `<cid>` is 4 lowercase hex digits | `default` | Up to 8 lines |
| `gesture.tap` `gesture.up` `gesture.down` `gesture.left` `gesture.right` | action, but not `default`, `click:*` or `gesture` | `none` | Used by any button set to `gesture` |

Action grammar:

```
default | none | mission_control | app_expose | show_desktop | desktop_left | desktop_right
| wheel_toggle | gesture | horizontal_scroll
| click:left | click:right | click:middle | click:back | click:forward
| key:<mods>:<vk>:<label>
```

- `<mods>`: `-` or any of `cmd`, `shift`, `alt`, `ctrl`, `fn` joined by `+` (written in that order).
- `<vk>`: decimal macOS virtual keycode 0…127.
- `<label>`: 1…11 bytes of UTF-8 with no `:` or newline; display text for the key only (e.g. `K`, `F5`, `←`).
  The daemon ignores it.
- A line that fails to parse is treated as absent.

Example:

```
dpi=1600
wheel_mode=smart
ss_threshold=12
wheel_torque=0
wheel_invert=1
autostart=1
button.0053=default
button.0056=key:cmd+shift:17:T
button.00c4=gesture
gesture.tap=wheel_toggle
gesture.up=mission_control
gesture.down=app_expose
gesture.left=desktop_left
gesture.right=desktop_right
```

### 4.2 Status file

Same syntax. Always all keys, in this order:

| Key | Values |
|---|---|
| `version` | `1` |
| `pid` | daemon pid; `0` after a clean exit |
| `perm_input` | `1` if `IOHIDCheckAccess(Listen)==0`, else `0` |
| `perm_post` | `1` if `IOHIDCheckAccess(Post)==0`, else `0` |
| `connected` | `1` when a device is open and set up; else `0` (then every key below is `0` / empty) |
| `name` | IOKit `Product` string, e.g. `MX Anywhere 3S` (max 47 bytes) |
| `battery` | 0…100, or `-1` unknown |
| `charging` | `0` \| `1` |
| `dpi` `dpi_min` `dpi_max` `dpi_step` `dpi_default` | integers; all `0` if no DPI feature |
| `ss_feature` | `0`, `2110` or `2111` — the feature ID as hex digits without `0x` (struct holds 0, 0x2110, 0x2111) |
| `wheel_mode` | `free` \| `ratchet` \| `smart` — current device state |
| `ss_threshold` | 1…50 current (device value clamped), `0` if n/a |
| `torque_cap` | `0` \| `1` |
| `wheel_torque` | 1…100 current, `0` if n/a |
| `invert_cap` | `0` \| `1` |
| `wheel_invert` | `0` \| `1` |
| `buttons` | comma-separated 4-hex CIDs that are divertable, reprogrammable and not virtual, device order, max 8 (here `0052,0053,0056,00c4`) |

The UI decides "service running" by `pid > 0 && kill(pid, 0) == 0`.

### 4.3 LaunchAgent plist

Written by the UI; `EXE` is the UI's own absolute executable path (`_NSGetExecutablePath` + `realpath`).

```xml
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>Label</key><string>com.mouselet.daemon</string>
<key>ProgramArguments</key><array><string>EXE</string><string>--daemon</string></array>
<key>RunAtLoad</key><true/>
<key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>
<key>ProcessType</key><string>Interactive</string>
<key>LimitLoadToSessionType</key><string>Aqua</string>
<key>AssociatedBundleIdentifiers</key><string>com.mouselet.Mouselet</string>
</dict></plist>
```

- Install: write plist, then `/bin/launchctl bootstrap gui/<uid> <plist>`.
- Remove: `/bin/launchctl bootout gui/<uid>/com.mouselet.daemon`, then unlink the plist.
- Restart: `/bin/launchctl kickstart -k gui/<uid>/com.mouselet.daemon`.
- The UI runs these with `posix_spawn` + `waitpid`, stdout/stderr to `/dev/null`.
- `KeepAlive/SuccessfulExit=false`: restart after a crash, not after `exit(0)` (SIGTERM, lock already held).

---

## 5. HID++ 2.0 wire protocol

### 5.1 Transport

Normalised 20-byte report `r[0..19]`:

| Byte | Request | Reply | Error reply | Event |
|---|---|---|---|---|
| `r[0]` | 0x11 | 0x11 | 0x11 | 0x11 |
| `r[1]` | 0xFF | 0xFF | 0xFF | 0xFF |
| `r[2]` | feature index | feature index | **0xFF** | feature index |
| `r[3]` | `fn<<4 \| SWID` | same | feature index | `event<<4 \| 0` |
| `r[4]` | param 0 | result 0 | `fn<<4 \| SWID` | data 0 |
| `r[5]` | param 1 | result 1 | error code | data 1 |
| `r[6..19]` | params, zero padded | results | 0 | data |

- `SWID` = **0x0B**. Events have software ID 0. Replies carrying another non-zero software ID belong to
  another program: ignore.
- Send: `IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput, 0x11, r, 20)` with `r[0] = 0x11` included **[M]**.
- Receive: the data element gives `r[1..19]`; set `r[0] = 0x11` yourself. (Fallback report callback gives
  `r[0..19]` directly.)
- Multi-byte integers are big-endian.
- Error codes: 1 unknown, 2 invalid argument, 3 out of range, 4 hardware error, 5 internal, 6 invalid feature
  index, 7 invalid function, 8 busy, 9 unsupported.

### 5.2 Synchronous call

`int hidpp_call(uint8_t feat, uint8_t fn, const uint8_t *params, int n, uint8_t reply[20])`

1. Device gone → return `-1`. (Index 0 is IRoot; callers must not call with the index of a feature that
   resolved to 0 = absent.)
2. Send. If `IOHIDDeviceSetReport` fails → mark device lost, return `-1` (no retry).
3. Wait: `CFRunLoopRunInMode(CFSTR("MLRPC"), remaining, false)` in a loop until matched or 1.0 s has passed.
   The queue callback matches a reply when `r[2]==feat && r[3]==(fn<<4|SWID)`, or an error when
   `r[2]==0xFF && r[3]==feat && r[4]==(fn<<4|SWID)`, then calls `CFRunLoopStop`.
4. Timeout → resend once (2 attempts total), then return `-1`.
5. Error code 8 (busy) → wait 50 ms in the same mode, retry, at most 3 times. Any other error → return
   `-(100+code)`; the caller skips that setting and carries on.
6. Success → return 0.

Run-loop rules (verified pattern **[M]**: default-mode timers did not fire during an `MLRPC` wait, queue
callbacks did):

- At startup: `CFRunLoopAddCommonMode(main, CFSTR("MLRPC"))`. The queue is scheduled once, in
  `kCFRunLoopCommonModes`. The IOHIDManager and the work source are scheduled in `kCFRunLoopDefaultMode` only.
- **Only `work()` may call `hidpp_call`.** `work()` is the perform callback of a version-0 `CFRunLoopSource`
  in the default mode. Every other callback (device matched/removed, reload notification, SIGTERM, queue
  events) only sets a flag in a `pending` bitmask, then `CFRunLoopSourceSignal` + `CFRunLoopWakeUp`.
- Pending bits, handled by `work()` in this order: `EXIT`, `SETUP` (device arrived), `RELOAD`, `APPLY`
  (0x1D4B), `WHEEL_TOGGLE`, `STATUS` (write status file + post notification). `work()` loops until the mask
  is empty.
- Events that arrive while a call is waiting are dispatched immediately by the queue callback; they must not
  call `hidpp_call` (they set bits instead). Button actions that are pure CGEvent/CoreDock run inline.
- The Darwin-notification and signal callbacks may fire during an `MLRPC` wait; since they only set bits,
  that is safe.

### 5.3 Calls

Feature index of feature `X` is written `i(X)`. "→" shows reply bytes starting at `r[4]`.

| # | Feature.fn | Request params (`r[4..]`) | Reply (`r[4..]`) | Used for |
|---|---|---|---|---|
| 1 | IRoot (index 0) fn 0 `getFeature` | `idHi idLo` | `index type version`; index 0 = absent | discovery |
| 2 | 0x1004 fn 1 `getStatus` | — | `percent levelMask chargeStatus extPower` | battery |
| 3 | 0x1000 fn 0 `getBatteryLevelStatus` | — | `percent nextPercent status` | battery fallback |
| 4 | 0x1B04 fn 0 `getCount` | — | `count` | controls |
| 5 | 0x1B04 fn 1 `getCidInfo` | `index` | `cidHi cidLo tidHi tidLo flags pos group gmask flags2` | controls |
| 6 | 0x1B04 fn 3 `setCidReporting` | `cidHi cidLo flags remapHi remapLo flags2` | echo | buttons |
| 7 | 0x2201 fn 1 `getSensorDpiList` | `0` | `sensor (hi lo)*` | DPI range |
| 8 | 0x2201 fn 2 `getSensorDpi` | `0` | `sensor dpiHi dpiLo defHi defLo` | DPI |
| 9 | 0x2201 fn 3 `setSensorDpi` | `0 dpiHi dpiLo` | `sensor dpiHi dpiLo` | DPI |
| 10 | 0x2111 fn 0 `getCapabilities` | — | `flags autoDisDefault torqueDefault maxForce` | torque cap = `flags & 1` |
| 11 | 0x2111 fn 1 `getRatchetControlMode` | — | `mode autoDisengage torque` | wheel state |
| 12 | 0x2111 fn 2 `setRatchetControlMode` | `mode autoDisengage torque` (0 = unchanged) | resulting `mode autoDisengage torque` | wheel |
| 13 | 0x2110 fn 0 `getRatchetControlMode` | — | `mode autoDisengage autoDisDefault` | fallback |
| 14 | 0x2110 fn 1 `setRatchetControlMode` | `mode autoDisengage 0` | echo | fallback |
| 15 | 0x2121 fn 0 `getWheelCapability` | — | `multiplier flags ratchets diameter` | invert cap = `flags & 0x08` |
| 16 | 0x2121 fn 1 `getWheelMode` | — | `mode` (bit 0 target, bit 1 hi-res, bit 2 invert) | wheel |
| 17 | 0x2121 fn 2 `setWheelMode` | `mode` | `mode` | invert |

Field details:

- **Battery 0x1004**: `percent` 0–100; `chargeStatus` 0 discharging, 1 charging, 2 slow charging, 3 complete,
  4 error. `charging = (chargeStatus is 1, 2 or 3)`. For 0x1000: `status` 0 discharging, 1–4 charging states;
  `charging = (status >= 1 && status <= 4)`.
- **DPI list**: read big-endian 16-bit words after the sensor byte until a zero word or end of report. A word
  ≥ 0xE000 is a step (`word - 0xE000`) between the previous and next word. If no step word appears, the list
  is discrete: `dpi_min` = smallest, `dpi_max` = largest, `dpi_step` = 0, and the daemon snaps to the nearest
  listed value. (This mouse: one range.)
- **SmartShift mode**: 1 = free spin, 2 = ratchet. `autoDisengage` 1…254 = SmartShift threshold, 0xFF = never
  disengage. Mapping:

  | Config | params (0x2111) | Status `wheel_mode` from device |
  |---|---|---|
  | `free` | `01 00 T` | mode 1 → `free` |
  | `ratchet` | `02 FF T` | mode 2 and autoDisengage 0xFF → `ratchet` |
  | `smart` | `02 ss_threshold T` | mode 2 otherwise → `smart` |

  `T` = `wheel_torque` if `torque_cap` and 1…100, else 0. For 0x2110 the third byte is always 0.
  Status `ss_threshold` = autoDisengage clamped to 1…50 (0xFF → 50).
- **setCidReporting flags**: bit 0 divert, bit 1 divert-valid, bit 4 rawXY, bit 5 rawXY-valid. `flags2` = 0.
  `remap` = target CID; own CID = default behaviour; 0 = leave as is (never send 0).

  | Action for the button | flags | remap |
  |---|---|---|
  | `default` | 0x22 | own CID |
  | `click:*` | 0x22 | target CID (left 0x0050, right 0x0051, middle 0x0052, back 0x0053, forward 0x0056) |
  | `gesture` | 0x33 | own CID |
  | anything else (incl. `none`) | 0x23 | own CID |

### 5.4 Events (software ID 0)

| Feature | `r[3]` | Payload | Handling |
|---|---|---|---|
| 0x1B04 | 0x00 | `r[4..11]` = up to four big-endian CIDs currently held; zero padded | diff against previous set → press / release |
| 0x1B04 | 0x10 | `r[4..5]` dx, `r[6..7]` dy, signed big-endian; +x right, +y towards the user | accumulate while a `gesture` button is held |
| 0x1004 | 0x00 | same as `getStatus` reply | update battery, set `STATUS` |
| 0x1000 | 0x00 | same as `getBatteryLevelStatus` reply | update battery, set `STATUS` |
| 0x1D4B | 0x00 | `status request reason` | device was reset / reconnected: set `APPLY` |
| 0x2121 | 0x10 | `state` (1 ratchet, 0 free) | ignore |

Event layouts for 0x1B04 and 0x1D4B are from the public HID++ documentation and Solaar **[I]** (no button
was pressed during probing); the 0x2121 event was observed **[M]**.

### 5.5 Connect, reconnect, exit

**Matching.** `IOHIDManager` with matching dictionary `{VendorID: 0x046D, DeviceUsagePage: 0xFF43,
DeviceUsage: 0x0202}`, matching + removal callbacks, scheduled on the main run loop in the default mode.
`IOHIDManagerOpen(mgr, kIOHIDOptionsTypeNone)` — a `kIOReturnNotPermitted` result is not fatal. A matched
device is accepted only if no device is active and its `PrimaryUsagePage`/`PrimaryUsage` properties are 1/2
(mouse). Accepted → retain, set `SETUP`.

**SETUP** (in `work()`):

1. `IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone)`. Failure → `connected=0`, refresh `perm_*`, set `STATUS`,
   keep the device reference (retried on `RELOAD`).
2. Find trigger and data elements (§3.1), prime `last[]`, create queue (depth 16), add both elements,
   register callback, schedule in common modes, start.
3. Resolve feature indices with call #1 for: 0x1B04, 0x2201, 0x2121, 0x1D4B, 0x1004 (if absent 0x1000),
   0x2111 (if absent 0x2110). Absent features disable their settings silently.
4. Read capabilities: #7, #10 (0x2111 only), #15, #4 then #5 for each index (keep CIDs whose `flags & 0x30
   == 0x30` and `flags & 0x80 == 0`, max 8; remember for each whether `flags2 & 1` allows rawXY).
5. Apply config (below). 6. Read state: #8, #11 or #13, #16, #2 or #3. 7. Set `STATUS`.

About 25 round trips ≈ 0.4 s at the measured 15 ms each.

**Apply config** (also on `RELOAD` after re-reading the file, and on `APPLY`):

1. `dpi != 0` and DPI feature present → #9 with the clamped, step-rounded value.
2. `wheel_mode != keep` and a SmartShift feature present → #12 / #14. If `wheel_mode == keep` but
   `wheel_torque` is 1…100 and `torque_cap` → #12 with `00 00 T`.
3. `wheel_invert != -1` and `invert_cap` → #17 with `0x04` or `0x00`.
4. For every kept CID → #6 per the table in §5.3. A `click:` target that is not among the device's CIDs, or
   `gesture` on a CID without rawXY, is treated as `default`.

On `RELOAD` also refresh `perm_*`, and if a device is held but not open, retry SETUP. After any apply, re-read
state (step 6) and set `STATUS`.

**Removal callback**: if it is the active device → stop and release the queue, release the device, clear all
feature indices and held-button state, `connected=0`, set `STATUS`. The daemon then idles with zero timers.

**Sleep / wake / mouse power cycle**: nothing is polled. If the BLE link drops, macOS removes the IOHIDDevice
and re-matches it later → SETUP runs again. If the device resets without re-enumerating, it announces itself
with the 0x1D4B event → `APPLY`. **[I]** — neither path was exercised during probing.

**EXIT** (SIGTERM, SIGINT — delivered through `dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, …,
dispatch_get_main_queue())` with `dispatch_source_set_event_handler_f`, after `signal(sig, SIG_IGN)`;
verified to run on the single main thread under `CFRunLoopRun` **[M]**): for every kept CID send #6 with
flags 0x22 and remap = own CID; write status with `pid=0`, `connected=0`; post `com.mouselet.status`;
`exit(0)`. DPI, wheel and inversion are left as they are.

**Startup order**: parse args → take the lock (fail → `exit(0)`) → load config → add `MLRPC` common mode →
work source → reload observer → signal sources → IOHIDManager → write initial status → `CFRunLoopRun()`.
`--daemon -v` logs one line per request, reply and event to stderr; without `-v` nothing is printed.

---

## 6. Button actions

Press = a CID appears in the 0x1B04 held-set that was not there before. Release = it disappears. Unless noted,
an action fires once, on press.

| Action | Where it runs | Implementation |
|---|---|---|
| `default` | device | not diverted, remap = own CID |
| `click:*` | device | 0x1B04 remap to the target CID. No daemon wakeup, no Accessibility. |
| `none` | daemon | diverted; event ignored |
| `mission_control` | daemon | `CoreDockSendNotification(CFSTR("com.apple.expose.awake"), 0)` |
| `app_expose` | daemon | `CoreDockSendNotification(CFSTR("com.apple.expose.front.awake"), 0)` |
| `show_desktop` | daemon | `CoreDockSendNotification(CFSTR("com.apple.showdesktop.awake"), 0)` |
| `desktop_left` / `desktop_right` | daemon | `CGSGetSymbolicHotKeyValue(79 / 81, &ke, &vk, &mods)`; if it returns 0 and `vk != 0xFFFF` post that key with those flags, else post vk 123 / 124 with flags 0x840000 |
| `key:m:vk:label` | daemon | post key down then key up with flags from `m` |
| `wheel_toggle` | daemon | set `WHEEL_TOGGLE`; in `work()`: #11 (or #13), then #12 (or #14) with mode `1` if it was 2, `2` if it was 1, other params 0 |
| `horizontal_scroll` | daemon | held button: a session event tap on scroll-wheel events (made on first press, enabled only while held) moves delta, fixed-point and point deltas from axis 1 to axis 2; needs Accessibility |
| `gesture` | daemon | see below |

If `CoreDockSendNotification` cannot be resolved, fall back to posting symbolic hotkey 32 / 33 / 36 the same
way as desktop switching.

**Posting a key** (all via pointers from `dlsym`):

```c
src = CGEventSourceCreate(1 /* kCGEventSourceStateHIDSystemState */);   /* created once, kept */
ev = CGEventCreateKeyboardEvent(src, vk, true);  CGEventSetFlags(ev, flags); CGEventPost(0 /* kCGHIDEventTap */, ev); CFRelease(ev);
ev = CGEventCreateKeyboardEvent(src, vk, false); CGEventSetFlags(ev, flags); CGEventPost(0, ev); CFRelease(ev);
```

Modifier flag bits (identical in `CGEventFlags` and `NSEventModifierFlags`): shift 0x20000, ctrl 0x40000,
alt 0x80000, cmd 0x100000, fn 0x800000.

**Lazy loading.** The first action that needs any of the symbols above calls
`dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY)` once and
caches the function pointers. Cost: +160 KB footprint from then on **[M]**. Signatures:

```c
int      CoreDockSendNotification(CFStringRef name, int unknown);
int      CGSGetSymbolicHotKeyValue(int hotKey, uint16_t *keyEquivalent, uint16_t *virtualKey, uint32_t *modifiers);
void    *CGEventSourceCreate(int stateID);
void    *CGEventCreateKeyboardEvent(void *source, uint16_t virtualKey, bool keyDown);
void     CGEventSetFlags(void *event, uint64_t flags);
void     CGEventPost(int tap, void *event);
```

Without Accessibility, `CGEventPost` silently does nothing; the daemon does not check before posting.

**Gesture.** A button with action `gesture` is diverted with rawXY. On press: `gx = gy = 0`, `fired = 0`.
On each rawXY event while held and not fired: add dx, dy. `threshold = max(100, current_dpi / 4)` counts
(¼ inch of travel). When `max(|gx|, |gy|) >= threshold`: fire `gesture.left` (gx < 0) / `gesture.right`
(gx > 0) if `|gx| >= |gy|`, else `gesture.up` (gy < 0) / `gesture.down` (gy > 0); set `fired = 1`. On
release with `fired == 0`: fire `gesture.tap`. Only one gesture button is tracked at a time; a second one
pressed meanwhile is ignored. Gesture slots accept every action except `default`, `click:*` and `gesture`.

---

## 7. Settings UI

### 7.1 Constraints

- One file, `src/ui.m`, Objective-C with ARC. `#import <AppKit/AppKit.h>` for declarations only.
- **Never name an AppKit or Foundation class as a receiver.** Use `#define C(n) ((Class)objc_getClass(#n))`
  and write `[C(NSWindow) alloc]`, `[C(NSButton) checkboxWithTitle:…]`. No `NSApp` global — use
  `[C(NSApplication) sharedApplication]`. No `@[]`, `@{}`, `@(n)` literals, no `NSLog`. `@"…"` literals are
  fine. The link line has no AppKit or Foundation, so a direct class reference is an undefined-symbol link
  error — that is the guard.
- The only compiled classes are subclasses of `NSObject` (root class lives in libobjc).
- First statement of `ui_main`: `dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW)`.
- Fixed frames, no Auto Layout, no nib, no menu bar beyond what is needed for ⌘Q and ⌘W (an application menu
  with Quit, and a File menu with Close Window).
- Activation policy `NSApplicationActivationPolicyRegular`; `[app activateIgnoringOtherApps:YES]`;
  `applicationShouldTerminateAfterLastWindowClosed:` returns `YES`.
- A second launch while a window is open is handled by LaunchServices (it activates the running instance).

### 7.2 Window

Title `Mouselet`. Style: titled, closable, miniaturizable; not resizable. Content width 440 pt; height as
needed (≈ 560 pt). Centered on first show. All labels use the system font, regular control size.

| # | Section | Control | Range / items | Enabled when | Writes |
|---|---|---|---|---|---|
| 1 | Header | Label, bold: device name, or `No mouse connected`, or `Background service is not running` | — | — | — |
| 2 | Header | Label, secondary colour: `Battery 80%` / `Battery 80% · charging` / empty | — | — | — |
| 3 | Permission | Label `Input Monitoring is required to talk to the mouse.` + button `Grant…` | — | shown only if Input Monitoring not granted | — |
| 4 | Permission | Label `Accessibility is required for keystroke and desktop actions.` + button `Grant…` | — | shown only if config needs it (§3.4) and not granted | — |
| 5 | Pointer | Slider `Pointer speed (DPI)` + value label | `dpi_min`…`dpi_max`, snapped to `dpi_step` | connected and `dpi_max > 0` | `dpi` |
| 6 | Wheel | Popup `Scroll wheel` | `SmartShift (automatic)`, `Ratchet`, `Free spin` | connected and `ss_feature != 0` | `wheel_mode` |
| 7 | Wheel | Slider `SmartShift sensitivity` + value label | 1…50 integer | row 6 = SmartShift | `ss_threshold` |
| 8 | Wheel | Slider `Ratchet force` + value label | 1…100 integer | `torque_cap` and row 6 ≠ Free spin | `wheel_torque` |
| 9 | Wheel | Checkbox `Reverse scroll direction (this mouse only)` | on / off | `invert_cap` | `wheel_invert` |
| 10 | Buttons | One row per CID in status `buttons`: label + popup | see 7.3 | connected | `button.<cid>` |
| 11 | Gestures | Five rows `Tap`, `Move up`, `Move down`, `Move left`, `Move right`: label + popup | see 7.3 | at least one button popup = Gesture | `gesture.*` |
| 12 | Footer | Checkbox `Run in the background at login` | on / off | always | `autostart` + LaunchAgent |
| 13 | Footer | Button `Restore Defaults` | — | always | see 7.5 |

Sliders are non-continuous (`setContinuous:NO`): the action fires on mouse-up, and that is when the value
label is updated and the config saved. Live label updates while dragging are not required.

Button row labels by CID: 0x0052 `Middle button`, 0x0053 `Back button`, 0x0056 `Forward button`, 0x00C4
`Wheel mode button`, 0x00C3 `Gesture button`, anything else `Button 0x%04X`.

When not connected, rows 5–11 are disabled and show the values from the config file (or the defaults in 7.4).
Rows 10 are then built from the `button.*` keys present in the config.

### 7.3 Action popups

Items, in order, with the action each writes:

| Title | Action | In button popups | In gesture popups |
|---|---|---|---|
| `Default` | `default` | yes | no |
| `Do nothing` | `none` | yes | yes |
| `Middle click` | `click:middle` | yes | no |
| `Back` | `click:back` | yes | no |
| `Forward` | `click:forward` | yes | no |
| `Mission Control` | `mission_control` | yes | yes |
| `App Exposé` | `app_expose` | yes | yes |
| `Show Desktop` | `show_desktop` | yes | yes |
| `Desktop left` | `desktop_left` | yes | yes |
| `Desktop right` | `desktop_right` | yes | yes |
| `Toggle wheel mode` | `wheel_toggle` | yes, if `ss_feature != 0` | yes, if `ss_feature != 0` |
| `Gesture (hold and move)` | `gesture` | yes | no |
| `Horizontal scroll (hold)` | `horizontal_scroll` | yes | no |
| `Keystroke: <shown>` | the current `key:` action | only if current action is `key:` | same |
| `Record keystroke…` | starts recording | yes | yes |

A button popup omits the `click:` item that equals the button's own function (e.g. no `Back` on 0x0053) —
`Default` already means that.

**Recording.** Choosing `Record keystroke…` shows a sheet on the window with the text `Press a key
combination` and a `Cancel` button, and installs
`[C(NSEvent) addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown handler:…]`. The first key-down gives
`vk = event.keyCode` and `mods = event.modifierFlags & (shift|ctrl|alt|cmd|fn)`; for keycodes 123–126 and
96–122 (arrows, F-keys) the `fn` bit is kept, otherwise it is cleared. The monitor returns `nil` (swallows the
event), is removed, and the sheet closes. Escape with no modifiers, or Cancel, aborts and restores the popup's
previous selection. `label`: from this table if the keycode is in it, else
`event.charactersIgnoringModifiers.uppercaseString` truncated to 11 bytes at a character boundary with `:`
replaced by `;`.

| vk | label | vk | label | vk | label |
|---|---|---|---|---|---|
| 36 | `Return` | 48 | `Tab` | 49 | `Space` |
| 51 | `Delete` | 53 | `Esc` | 117 | `Fwd Del` |
| 123 | `←` | 124 | `→` | 125 | `↓` |
| 126 | `↑` | 115 | `Home` | 119 | `End` |
| 116 | `Page Up` | 121 | `Page Down` | 122, 120, 99, 118, 96, 97, 98, 100, 101, 109, 103, 111 | `F1`…`F12` |

Shown as: modifier symbols in the order `⌃⌥⇧⌘` (plus `fn ` prefix when only fn is set for a non-table key)
followed by the label, e.g. `Keystroke: ⇧⌘T`.

### 7.4 Loading and saving

- **Initial values**: for each control, the config value if the key is present and not "keep"; otherwise the
  current device value from the status file; otherwise: DPI 1000, wheel `SmartShift`, threshold 12, torque
  50, invert off, buttons `Default`, gestures `Do nothing`.
- **Save** happens on every control action, immediately: build the complete `ml_config` from all controls,
  `ml_config_save`, then `notify_post("com.mouselet.reload")`. A control that is disabled because the device
  lacks the capability keeps the "keep" value (`dpi=0`, `wheel_mode=keep`, `wheel_torque=0`,
  `wheel_invert=-1`). Before the user's first change nothing is written, so merely opening the window never
  alters the mouse.
- **Refresh**: observe `com.mouselet.status` with
  `CFNotificationCenterAddObserver(CFNotificationCenterGetDarwinNotifyCenter(), …)`. On each notification
  reload the status file and update rows 1–4, enabled states, slider ranges and — when the set of `buttons`
  changes — rebuild rows 10. Do not overwrite a control's value while the user is tracking it.
- On launch, after building the window, post `com.mouselet.reload` once so the daemon refreshes battery and
  status.

### 7.5 First run, service and permissions

At launch, in this order:

1. Load config and status.
2. **LaunchAgent**: if `autostart != 0` and (the plist is missing, or its `EXE` differs from the UI's own
   executable path): write the plist, `bootout` (ignore failure), `bootstrap`. If `autostart != 0`, the plist
   is right, but the service is not running: `bootstrap` (ignore "already loaded"), then `kickstart`.
3. **Input Monitoring**: `IOHIDCheckAccess(kIOHIDRequestTypeListenEvent)`. If not 0, show row 3.
   `Grant…` calls `IOHIDRequestAccess(kIOHIDRequestTypeListenEvent)` (registers the app in the list and shows
   the system prompt the first time) and opens
   `x-apple.systempreferences:com.apple.preference.security?Privacy_ListenEvent`
   via `[[C(NSWorkspace) sharedWorkspace] openURL:]`.
4. **Accessibility**: evaluated at launch and after every save. If the config contains a `key:`,
   `desktop_left` or `desktop_right` action and `IOHIDCheckAccess(kIOHIDRequestTypePostEvent) != 0`, show
   row 4. `Grant…` calls `IOHIDRequestAccess(kIOHIDRequestTypePostEvent)` and opens
   `x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility`.
5. While row 3 or 4 is visible, a 1 s repeating `NSTimer` re-checks. When Input Monitoring flips to granted:
   hide the row and `kickstart -k` the service (a fresh process is guaranteed to see the grant). When
   Accessibility flips to granted: hide the row; no restart. The timer is invalidated when both rows are
   hidden — the UI has no timers otherwise.

Header text (row 1) logic: service not running → `Background service is not running`; running and
`connected=0` → `No mouse connected`; else the device name.

`Run in the background at login` off: save `autostart=0`, `bootout`, unlink the plist. On: save
`autostart=1`, write plist, `bootstrap`.

`Restore Defaults`: after an `NSAlert` confirmation, save a config that contains `dpi=<dpi_default>`,
`wheel_mode=smart`, `ss_threshold=12`, `wheel_torque=0`, `wheel_invert=0`, every button `default`, every
gesture `none`, `autostart` unchanged; then reload the controls.

---

## 8. Build

### 8.1 Source layout and bundle

```
mouselet/
  DESIGN.md
  Makefile
  Info.plist                 (XML source)
  scripts/make-cert.sh
  src/mouselet.h               shared contract (§9.2, verbatim)
  src/main.c                 mode dispatch
  src/config.c               config + status files, action text, paths, notify
  src/daemon.c               IOHID, HID++, apply, events
  src/actions.c              CoreDock / CGEvent actions
  src/ui.m                   settings window, permissions, LaunchAgent
  build/Mouselet.app/Contents/Info.plist              (binary plist)
  build/Mouselet.app/Contents/MacOS/Mouselet
  build/Mouselet.app/Contents/_CodeSignature/CodeResources
```

No `PkgInfo`, no `Resources`, no icon.

### 8.2 Flags

Always `/usr/bin/clang` (never `cc` — it is aliased on this machine). The Makefile sets `SHELL := /bin/bash`.

```make
CC      := /usr/bin/clang
CFLAGS  := -Oz -flto -std=c99 -Wall -Wextra -Wno-unused-parameter \
           -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables \
           -fvisibility=hidden -fno-common -arch arm64 -mmacosx-version-min=13.0
OBJCFLAGS := $(filter-out -std=c99,$(CFLAGS)) -fobjc-arc
LDFLAGS := -flto -arch arm64 -mmacosx-version-min=13.0 \
           -Wl,-dead_strip -Wl,-dead_strip_dylibs -Wl,-x \
           -Wl,-no_function_starts -Wl,-no_data_in_code_info -Wl,-no_data_const \
           -framework CoreFoundation -framework IOKit -lobjc
```

- `-Wl,-no_data_const`: one data segment instead of two (−16 KB) **[M]**.
- `-Wl,-dead_strip_dylibs`: drops the `Foundation` load command that the clang driver adds for ARC **[M]**.
  The final `otool -L` must list exactly CoreFoundation, IOKit, libobjc, libSystem.
- Compile each file to `build/*.o` (`-c`), link once. Do not pass `-Wl,…` when compiling (harmless warnings).
- No `-framework AppKit`, `-framework Foundation` or `-framework ApplicationServices`, ever.
- arm64 only; a universal binary would double the size.

Size budget: `__TEXT` ≤ 16,384 B keeps the ad-hoc binary at ≈ 35 KB; crossing it costs one more 16 KB page
(≈ 51 KB). `make size` prints `size -m` and fails if the executable exceeds 56,000 B.

### 8.3 Makefile targets

| Target | Does |
|---|---|
| `all` (default) | objects → `build/Mouselet.app/Contents/MacOS/Mouselet`; `plutil -convert binary1 -o build/Mouselet.app/Contents/Info.plist Info.plist`; sign |
| `sign` | see 8.4 |
| `size` | `ls -l`, `size -m`, `otool -L`, budget check |
| `install` | `ditto build/Mouselet.app /Applications/Mouselet.app`; if the agent is loaded, `launchctl kickstart -k gui/$$(id -u)/com.mouselet.daemon` |
| `uninstall` | `launchctl bootout gui/$$(id -u)/com.mouselet.daemon` (ignore failure); remove the plist, the app and the data directory |
| `cert` | `scripts/make-cert.sh` |
| `clean` | `rm -rf build` |

### 8.4 Signing

```make
SIGN_ID ?= $(shell security find-identity -p codesigning 2>/dev/null | grep -q '"Mouselet Local Signing"' && echo 'Mouselet Local Signing' || echo -)
```

- Ad-hoc (`SIGN_ID = -`): `codesign -f -s - -i com.mouselet.Mouselet build/Mouselet.app`
- Certificate: `codesign -f -s "$(SIGN_ID)" --timestamp=none --signature-size 4096 -i com.mouselet.Mouselet build/Mouselet.app`
- Then `codesign -v build/Mouselet.app` and `codesign -d -r- build/Mouselet.app` (print the designated
  requirement so the developer can see which kind was produced).

`scripts/make-cert.sh` (run once, by the user; it changes their login keychain): create an RSA-2048
self-signed certificate, CN `Mouselet Local Signing`, 10 years, with `basicConstraints=critical,CA:false`,
`keyUsage=critical,digitalSignature`, `extendedKeyUsage=critical,codeSigning`, using `/usr/bin/openssl req
-x509 -newkey rsa:2048 -nodes`, package it with `/usr/bin/openssl pkcs12 -export -name "Mouselet Local
Signing"`, and import it with `security import id.p12 -k ~/Library/Keychains/login.keychain-db -P <pw> -T
/usr/bin/codesign`. Delete the temporary key files afterwards. This exact recipe (in a scratch keychain)
produced a working identity **[M]**. The first `codesign` with it shows a keychain prompt: choose *Always
Allow*.

Recommendation: use the certificate. It costs ≈ 4 KB and avoids re-granting two permissions after every
build. Ad-hoc remains the default when the identity does not exist, so the build never blocks.

### 8.5 Info.plist (source)

```xml
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>com.mouselet.Mouselet</string>
<key>CFBundleExecutable</key><string>Mouselet</string>
<key>CFBundleName</key><string>Mouselet</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>0.1</string>
<key>CFBundleVersion</key><string>1</string>
<key>LSMinimumSystemVersion</key><string>13.0</string>
<key>NSHighResolutionCapable</key><true/>
<key>NSPrincipalClass</key><string>NSApplication</string>
</dict></plist>
```

No `LSUIElement`: the settings window is an ordinary app while open. The daemon never touches AppKit or
LaunchServices, so it has no Dock icon.

---

## 9. Work packages

Three packages, no shared files. Each implementer reads this whole document.

### 9.1 Ownership

| Package | Creates (and is the only one to edit) | Depends on |
|---|---|---|
| **WP-A Daemon** | `src/daemon.c`, `src/actions.c` | `mouselet.h` API from WP-C |
| **WP-B Settings UI** | `src/ui.m` | `mouselet.h` API from WP-C |
| **WP-C Core + build** | `src/mouselet.h`, `src/main.c`, `src/config.c`, `Makefile`, `Info.plist`, `scripts/make-cert.sh` | symbols `daemon_main`, `ui_main` |

- `src/mouselet.h` must be byte-for-byte the text in §9.2. WP-A and WP-B may write that same text to
  `src/mouselet.h` if the file does not exist yet, so they can compile; they must not change it. A needed
  change is reported back, not made.
- Each package verifies with `/usr/bin/clang -c` using the §8.2 flags, plus a throwaway `main` kept outside
  `src/` (in the scratchpad) for running. WP-A can test against the real mouse; that requires Input
  Monitoring for the terminal app the test is started from.
- File-local helpers are `static`. Only the symbols in §9.2 have external linkage. `actions.c` exports
  exactly `void ml_action_run(const ml_action *a);` declared by WP-A inside `daemon.c` with `extern` (it is
  WP-A-internal, not part of the shared header). `ML_ACT_WHEEL_TOGGLE`, `ML_ACT_GESTURE`, `ML_ACT_DEFAULT`,
  `ML_ACT_NONE` and `ML_ACT_CLICK` never reach `ml_action_run`; `daemon.c` handles them.

### 9.2 `src/mouselet.h` (verbatim)

```c
/* mouselet.h - shared contract between main.c, config.c, daemon.c, actions.c, ui.m.
   Defined by DESIGN.md section 9.2. Do not edit. */
#ifndef MOUSELET_H
#define MOUSELET_H

#include <stdint.h>

#define ML_BUNDLE_ID    "com.mouselet.Mouselet"
#define ML_AGENT_LABEL  "com.mouselet.daemon"
#define ML_NOTE_RELOAD  "com.mouselet.reload"   /* UI -> daemon */
#define ML_NOTE_STATUS  "com.mouselet.status"   /* daemon -> UI */
#define ML_MAX_BUTTONS  8

/* Action types. Text forms are listed in DESIGN.md section 4.1. */
enum {
    ML_ACT_DEFAULT = 0,     /* "default" */
    ML_ACT_NONE,            /* "none" */
    ML_ACT_CLICK,           /* "click:<name>", arg = target CID */
    ML_ACT_KEY,             /* "key:<mods>:<vk>:<label>", arg = vk, mods, label */
    ML_ACT_MISSION_CONTROL, /* "mission_control" */
    ML_ACT_APP_EXPOSE,      /* "app_expose" */
    ML_ACT_SHOW_DESKTOP,    /* "show_desktop" */
    ML_ACT_DESKTOP_LEFT,    /* "desktop_left" */
    ML_ACT_DESKTOP_RIGHT,   /* "desktop_right" */
    ML_ACT_WHEEL_TOGGLE,    /* "wheel_toggle" */
    ML_ACT_GESTURE          /* "gesture" */
};

/* Modifier bits: same values as CGEventFlags / NSEventModifierFlags. */
#define ML_MOD_SHIFT 0x00020000u
#define ML_MOD_CTRL  0x00040000u
#define ML_MOD_ALT   0x00080000u
#define ML_MOD_CMD   0x00100000u
#define ML_MOD_FN    0x00800000u

typedef struct {
    uint8_t  type;       /* ML_ACT_* */
    uint16_t arg;        /* CLICK: target CID. KEY: virtual keycode. else 0 */
    uint32_t mods;       /* KEY: ML_MOD_* bits. else 0 */
    char     label[12];  /* KEY: NUL-terminated UTF-8 display text. else "" */
} ml_action;

enum { ML_WHEEL_KEEP = 0, ML_WHEEL_FREE, ML_WHEEL_RATCHET, ML_WHEEL_SMART };
enum { ML_G_TAP = 0, ML_G_UP, ML_G_DOWN, ML_G_LEFT, ML_G_RIGHT, ML_G_COUNT };

typedef struct {
    int dpi;            /* 0 = keep */
    int wheel_mode;     /* ML_WHEEL_* */
    int ss_threshold;   /* 1..50 */
    int wheel_torque;   /* 0 = keep, 1..100 */
    int wheel_invert;   /* -1 = keep, 0, 1 */
    int autostart;      /* 0 or 1; UI only */
    int nbuttons;       /* 0..ML_MAX_BUTTONS */
    struct { uint16_t cid; ml_action act; } buttons[ML_MAX_BUTTONS];
    ml_action gesture[ML_G_COUNT];
} ml_config;

typedef struct {
    int  pid;
    int  perm_input, perm_post;
    int  connected;
    char name[48];
    int  battery;       /* 0..100, -1 unknown */
    int  charging;
    int  dpi, dpi_min, dpi_max, dpi_step, dpi_default;
    int  ss_feature;    /* 0, 0x2110, 0x2111 */
    int  wheel_mode;    /* ML_WHEEL_FREE / RATCHET / SMART; ML_WHEEL_KEEP if n/a */
    int  ss_threshold;
    int  torque_cap, wheel_torque;
    int  invert_cap, wheel_invert;
    int  nbuttons;
    uint16_t buttons[ML_MAX_BUTTONS];
} ml_status;

/* ---- config.c (WP-C) ---- */

/* Fill with the "absent" defaults of section 4.1: dpi 0, ML_WHEEL_KEEP, ss_threshold 12,
   wheel_torque 0, wheel_invert -1, autostart 1, nbuttons 0, gestures ML_ACT_NONE. */
void ml_config_defaults(ml_config *c);

/* Read <dir>/config. Always leaves *c fully valid (defaults for anything missing or invalid;
   numeric values clamped to the documented ranges). Returns 0 if the file was read, -1 if it
   does not exist or cannot be opened. */
int  ml_config_load(ml_config *c);

/* Write <dir>/config atomically, every key of section 4.1 in table order, creating the directory
   if needed. Returns 0 or -1. */
int  ml_config_save(const ml_config *c);

/* Read <dir>/status. Zero-fills *s first (battery = -1). Returns 0 if read, -1 otherwise. */
int  ml_status_load(ml_status *s);

/* Write <dir>/status atomically in the key order of section 4.2. When s->connected == 0 the device
   keys are written as 0 / empty regardless of the struct contents. Returns 0 or -1. */
int  ml_status_save(const ml_status *s);

/* Parse / format the action grammar of section 4.1.
   ml_action_parse returns 0 on success, -1 on error (then *a is ML_ACT_DEFAULT).
   ml_action_format writes a NUL-terminated string and returns its length, or -1 if cap is too
   small (48 bytes always suffices). */
int  ml_action_parse(const char *text, ml_action *a);
int  ml_action_format(const ml_action *a, char *buf, int cap);

/* 1 if posting synthetic key events is needed for this config (any KEY, DESKTOP_LEFT or
   DESKTOP_RIGHT among the buttons, or among the gestures when some button is GESTURE). */
int  ml_config_needs_post(const ml_config *c);

/* Absolute path of the data directory, no trailing slash. Static storage. Creates nothing. */
const char *ml_dir(void);

/* notify_post(name). */
void ml_notify(const char *name);

/* ---- entry points ---- */
int daemon_main(int verbose);   /* WP-A, daemon.c. Returns the process exit code. */
int ui_main(void);              /* WP-B, ui.m.     Returns the process exit code. */

#endif
```

### 9.3 `main.c` (WP-C)

```
argv[1] == "--daemon"            -> return daemon_main(argc > 2 && !strcmp(argv[2], "-v"));
argv[1] == "--version"           -> print "Mouselet 0.1", return 0
otherwise (including "-psn_…")   -> return ui_main();
```

### 9.4 Contract notes

- `config.c` uses only libc and `<notify.h>` (`open`/`read`/`write`/`rename`/`mkdir`, `strtol`); no stdio
  `FILE` streams and no CoreFoundation, to keep it small. `snprintf` is allowed.
- `click:` names ↔ CIDs: left 0x0050, right 0x0051, middle 0x0052, back 0x0053, forward 0x0056.
  `ml_action_format` of a CLICK with any other CID returns `default`.
- The UI never reads HID; the daemon never reads `autostart` or `label`.
- The daemon writes the status file and posts `com.mouselet.status` only from `work()` (bit `STATUS`), at most
  once per `work()` run.
- The UI is responsible for the LaunchAgent plist; the daemon never touches launchd.

### 9.5 Acceptance checks (integration, after all three land)

1. `make && make size`: `otool -L` shows only CoreFoundation, IOKit, libobjc, libSystem; size within budget.
2. `build/Mouselet.app/Contents/MacOS/Mouselet --daemon -v` from a terminal that has Input Monitoring: prints the
   discovered feature indices matching §2.3 and writes a status file matching §2.4–2.8.
3. With the daemon idle and the mouse moving: `top -pid` shows 0.0 % CPU and no growth in context switches
   (the filtered queue is working).
4. `notifyutil -p com.mouselet.reload` after editing `config` by hand applies the change.
5. `kill -TERM` the daemon: all controls read back undiverted (`probe` shows `flags 0x00`).
6. Opening the app shows the device name and battery; closing the window ends the UI process.

---

## 10. Risks and open questions

| # | Item | Status | Mitigation |
|---|---|---|---|
| 1 | TCC attribution of our own bundle to "Mouselet" for a launchd-started main executable, and the UI sharing that grant | **[I]** — not tested (would raise prompts) | If the daemon turns out to be listed separately, the UI's `Grant…` flow still works because the daemon's own first open also registers it; worst case the user enables two entries |
| 2 | Whether an Accessibility grant alone also satisfies `IOHIDCheckAccess(Listen)` / `(Post)` | **[I]** unknown | UI checks the two services separately and asks for each |
| 3 | `CGEventPost` of Ctrl+←/→ switching desktops, and of arbitrary keystrokes, from the daemon | **[I]** — the probing session had no Accessibility | If desktop switching fails at the HID tap, try `kCGSessionEventTap` (1) |
| 4 | `com.apple.expose.front.awake` and `com.apple.showdesktop.awake` | **[I]** — only `com.apple.expose.awake` was fired | Fallback to symbolic hotkeys 33 / 36 is specified |
| 5 | `CoreDockSendNotification`, `CGSGetSymbolicHotKeyValue` are private | works today **[M]** | resolved by `dlsym`; a missing symbol degrades to the fallback, never a crash |
| 6 | Diverted-button and rawXY event layouts; gesture feel and threshold | **[I]** — no button was pressed while probing | first thing WP-A should verify with `-v` |
| 7 | Reconnect after sleep / power cycle: re-enumeration vs 0x1D4B, and whether settings survive | **[I]** | both paths re-apply everything; cheap |
| 8 | Scrolling with the invert bit set | set/readback **[M]**, feel **[I]** | — |
| 9 | Self-signed identity keeps TCC grants across rebuilds | DR is stable **[M]**; TCC acceptance **[I]** | ad-hoc still works, with re-granting |
| 10 | The trigger/data element layout is IOHIDFamily behaviour, not a documented contract | **[M]** on macOS 27.2.1 only | report-callback fallback when the elements are not found |
| 11 | Other Logitech mice (0x2202 extended DPI, 0x2150 thumb wheel, receivers) | not supported | features are discovered, absent ones are skipped; receivers need device index ≠ 0xFF |
| 12 | Logi Options+ running at the same time would fight over diversion | not present on this machine **[M]** | document: quit Options+ |
| 13 | `__TEXT` may exceed 16 KB once everything is implemented | unknown | budget in `make size`; +16 KB if it happens |
| 14 | macOS "Background Items" may let the user disable the agent in System Settings | expected | UI reports `Background service is not running` |

Session note: to run the probe, Input Monitoring was granted (by the user, during the session) to the app
that hosts the terminal session. It is not needed by Mouselet itself and can be switched off again in System
Settings → Privacy & Security → Input Monitoring.


---

## 11. Multi-mouse support (v0.2 addendum)

Supersedes the "one mouse" parts of sections 1.3, 4, 5.5, 7 and 9.2. Scope: up to `ML_MAX_DEVICES` (4)
Logitech HID++ 2.0 mice connected **directly over Bluetooth LE** at the same time, each with its own
settings. Still out: Bolt/Unifying receivers, keyboards.

Headroom when this was written (measured on the v0.1 build): `__TEXT` has 2,235 B free before it needs a
third 16 KB page (which would add 16 KB to the file); `__DATA` has about 3.7 KB free including `__bss`.
Budget for this change: `daemon.c` + `actions.c` at most +1,000 B of `__text`, `ui.m` +700 B,
`config.c` +400 B.

### 11.1 Device id

`<pid>-<serial>`: the IOKit `ProductID` as 4 lowercase hex digits, a `-`, then the IOKit `SerialNumber`
string lower-cased with every character outside `[0-9a-z]` dropped. Measured on this mouse:
`ProductID` 45111, `SerialNumber` "1A2B3C4D" -> `b037-1a2b3c4d`. If `SerialNumber` is missing or empty
after filtering, use the `LocationID` as 8 lowercase hex digits instead. Truncate to `ML_ID_LEN - 1`.
The daemon computes it; the UI only ever copies ids out of the status file.

### 11.2 Files

| File | Written by | Content |
|---|---|---|
| `<dir>/config` | UI | Global file. Same format as 4.1. Its `autostart` is the only autostart that counts. Its other keys are the **template** for any mouse that has no file of its own (this is also how a v0.1 config carries over). |
| `<dir>/config-<id>` | UI | That mouse's settings, format 4.1 (its `autostart` line is written but ignored by everyone). |
| `<dir>/status` | daemon | Global file: `version`, `pid`, `perm_input`, `perm_post`, then the new key `devices`, then the device keys of 4.2 written as for `connected=0`. |
| `<dir>/status-<id>` | daemon | One per connected mouse: all keys of 4.2 for that mouse; `devices` is written empty. Unlinked by the daemon when the mouse goes away and at exit. |

`devices` = comma-separated ids of the mice that are open and set up, in the order they connected, at most
4, empty when none. In the file it comes right after `perm_post`.

Loading a mouse's config, daemon and UI alike: `if (ml_config_load(id, &c) < 0) ml_config_load(NULL, &c);`

### 11.3 API changes (`mouselet.h`, already applied)

`ML_MAX_DEVICES`, `ML_ID_LEN`; `ml_status` gains `ndevices` and `devices[][]`; the four load/save
functions take a leading `const char *id` (NULL = global file). Everything else is unchanged.

### 11.4 Daemon

- All per-device state (device ref, queue, feature indices, DPI range, held buttons, gesture tracking,
  config, status, pending bits) moves into `struct mouse`, in a static array of `ML_MAX_DEVICES`. A mouse
  that matches when the array is full, or whose id equals one already open, is ignored.
- Still exactly one synchronous HID++ call in flight at a time, made only from `work()`. The input
  callback's context identifies the mouse; a reply is only accepted from the mouse that was asked. Events
  from other mice that arrive during the wait set pending bits on their own mouse, as events do today.
- `work()` handles EXIT first, then for each mouse its pending bits in the existing order.
- Reload notification: reload the config of every open mouse and re-apply.
- Status: a mouse's STATUS bit rewrites `status-<id>`. The global `status` is rewritten when the set of
  connected mice or a permission changes, and at start and exit. `com.mouselet.status` is posted at most
  once per `work()` run.
- Removal: undo nothing on the device (it is gone), free the slot, unlink `status-<id>`, rewrite global.
- Exit: undivert on every open mouse, unlink every `status-<id>`, write the global file with `pid=0` and
  `devices=` empty.
- Button actions stay global code; `wheel_toggle` and gestures act on the mouse whose button was pressed.

### 11.5 Settings UI

- Row 1: with two or more ids in `devices`, the name label is replaced by an `NSPopUpButton` listing each
  mouse's `name` from its `status-<id>`; equal names get ` 2`, ` 3` appended in list order. With one mouse
  it is the plain label as before; with none, `No mouse connected`.
- The selection is kept by id while the window is open. If the selected mouse disappears, the first in the
  list is selected. Changing the selection reloads every control from that mouse's config and status and
  writes nothing.
- Every control except `Run in the background at login` reads and writes the selected mouse's
  `config-<id>`. Battery text is the selected mouse's. `Restore Defaults` affects the selected mouse only.
- `Run in the background at login`: load the global `config`, change `autostart`, save the global `config`.
  At launch `autostart` is read from the global file only.
- Whether the Accessibility row is needed is evaluated over the selected mouse's config (as today).

### 11.6 Not verifiable with one physical mouse

Two mice connected at once, reply routing between two real devices, and the device picker with real data.
Implementers test these with simulated input and say so.


---

## 12. Menu bar icon (v0.3 addendum)

The user asked for a menu bar icon and accepted its cost (an always-loaded AppKit process, about 20 MB
while it is on). It is a checkbox, **on by default**; off means nothing extra runs.

Headroom when this was written, after adding `-Wl,-objc_stubs_small -Wl,-no_compact_unwind` to the link:
`__TEXT` 2,171 B free before a third 16 KB page; `__DATA` about 2,090 B free including `__bss`. Note that
`__cstring` and `__TEXT,__const` are renamed into `__DATA` at link time, while Objective-C selector names
(`__objc_methname`) and stubs stay in `__TEXT`. Budget for this change: at most +1,600 B in `__TEXT`
sections in the linked binary and +700 B in `__DATA`.

### 12.1 Process model

- Third mode of the same executable: `Mouselet --menubar` -> `int menubar_main(void)` in `ui.m`
  (`main.c` dispatches it; declared in `mouselet.h`).
- Run by its own LaunchAgent, label `com.mouselet.menubar` (`ML_MENUBAR_LABEL`), plist
  `~/Library/LaunchAgents/com.mouselet.menubar.plist`: identical to section 4.3 except the label and the
  argument `--menubar`. The daemon is not involved and does not change.
- The process dlopens AppKit like the settings UI, sets activation policy **accessory** (no Dock icon),
  and owns one `NSStatusItem`.
- It does no periodic work and observes no notification: everything is read when the menu is opened
  (`menuNeedsUpdate:`), so an idle menu bar process causes no wakeups of its own.

### 12.2 Icon and menu

- Icon: the SF Symbol `computermouse` as a template image
  (`+[NSImage imageWithSystemSymbolName:accessibilityDescription:]`), so it follows light/dark menu bars.
  No title text.
- Menu, rebuilt on every open from the global `status` and each `status-<id>`:
  1. One disabled line per mouse in `devices`: `<name>  <battery>%`, with ` charging` appended when
     charging, and no battery part when `battery < 0`. Equal names get ` 2`, ` 3` as in 11.5.
     If the service is not running (`pid` dead): one disabled line `Background service is not running`.
     If it runs with no mouse: `No mouse connected`.
  2. Separator.
  3. `Open Mouselet Settings…` — starts the settings window as a **separate process**: `posix_spawn` of
     the process's own executable path with no arguments. The menu bar process remembers the child's pid
     (with `SIGCHLD` ignored so it never becomes a zombie); if that pid is still alive it activates that
     app (`NSRunningApplication`) instead of spawning a second one.
  4. `Hide Menu Bar Icon` — loads the global `config`, sets `menubar=0`, saves it, removes its own plist
     and boots out its own agent (which ends the process).
- Launch Services treats the menu bar process as the running instance of the bundle, so opening
  Mouselet.app from Finder/Spotlight while it runs only "reopens" it. The app delegate therefore implements
  `applicationShouldHandleReopen:hasVisibleWindows:` and does the same as `Open Mouselet Settings…`.

### 12.3 Config and settings window

- New key in the **global** `config` only: `menubar` = `0` | `1`, default `1` when absent. It is written
  right after `autostart`; `ml_config` gains `int menubar;` (UI-only, like `autostart`; the daemon ignores
  it; in a per-mouse file it is written but ignored).
- Settings window: a checkbox `Show in menu bar` directly under `Run in the background at login`.
  Toggling it loads the global `config`, sets `menubar`, saves, and installs (write plist, bootout,
  bootstrap) or removes (bootout, unlink plist) the `com.mouselet.menubar` agent — same code path as the
  daemon's agent, parameterised by label and argument.
- At settings launch, the 7.5 step-2 logic is applied to the menu bar agent too: if `menubar != 0` and the
  plist is missing or points at a different executable, (re)install it; if the plist is right but the
  agent is not running, bootstrap + kickstart.
- `Run in the background at login` and `Show in menu bar` are independent: the icon can run without the
  daemon and then shows `Background service is not running`.
