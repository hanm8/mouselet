# Mouselet

## ⬇️ [**Download Mouselet.dmg from the latest release**](https://github.com/hanm8/mouselet/releases/latest/download/Mouselet.dmg)

**Open the disk image and drag Mouselet onto Applications.** Signed and notarized by Apple; Apple Silicon, macOS 13 or later. All versions: [Releases](https://github.com/hanm8/mouselet/releases).

A tiny replacement for Logitech Options+ on macOS. One 77 KB app is the background service, the
settings window and the menu bar icon.

Not affiliated with or endorsed by Logitech. Logitech, Logi Options+, MX Anywhere and LIFT are trademarks of Logitech; they are used here only to say which mice the app works with.

## What it does

- Pointer speed (DPI) per mouse
- Wheel: SmartShift, free spin or ratchet, ratchet force, reverse scroll direction (on mice that have these)
- Button remapping: another click, a keystroke, Mission Control, App Exposé, Show Desktop, desktop
  left/right, wheel-mode toggle, horizontal scroll while held, or gestures (hold a button and move)
- Up to 4 mice at once, each with its own settings
- Battery level in the settings window and the menu bar menu
- Optional menu bar icon; optional start at login

## Numbers

Measured on an Apple Silicon Mac, macOS 27:

| | |
|---|---|
| App | 77 KB (60 KB download), including Apple's signature |
| Background service | about 2.4 MB with one mouse, 2.6 MB with two; 0% CPU when idle; no wakeups on mouse movement |
| Menu bar icon (optional) | about 11-19 MB |
| Settings window | about 26-29 MB, only while it is open |

## Supported

- Apple Silicon Macs, macOS 13 or later
- Logitech HID++ 2.0 mice connected **directly over Bluetooth**
- Tested on: MX Anywhere 3S, LIFT

Not supported yet: Bolt and Unifying USB receivers, keyboards, per-app profiles, Intel Macs.

Quit Logi Options+ before using Mouselet; the two would fight over the mouse.

## Install

1. Download `Mouselet.dmg` from the [latest release](../../releases/latest) and open it.
2. Drag `Mouselet.app` onto the `Applications` shortcut in the window.
3. Open Mouselet. It is signed with a Developer ID and notarized by Apple, so it opens normally.
   Click **Grant…** and switch Mouselet on under
   System Settings → Privacy & Security → **Input Monitoring**. macOS does not let any app talk to the
   mouse without it. **Accessibility** is only needed if you map a button to a keystroke or to
   desktop switching, or to horizontal scroll.

Opening the app installs two per-user login agents (`com.mouselet.daemon`, `com.mouselet.menubar`) in
`~/Library/LaunchAgents`. Both have a checkbox in the settings window.

Settings are plain text files in `~/Library/Application Support/Mouselet/`.

### Uninstall

Turn off both checkboxes in the settings window, then delete `/Applications/Mouselet.app` and
`~/Library/Application Support/Mouselet`. From a source checkout, `make uninstall` does the same.

## Build

Needs only the Xcode Command Line Tools.

```
make            # builds build/Mouselet.app, ad-hoc signed
make size       # prints the size and checks the budget
make install    # copies it to /Applications
make dmg        # builds build/Mouselet.dmg for a release
```

An ad-hoc signed app loses its Input Monitoring grant every time it is rebuilt. `make cert` creates a
self-signed code-signing certificate in your login keychain so the grant survives rebuilds; read
`scripts/make-cert.sh` before running it.

### Releasing

Push a version tag and GitHub Actions builds the disk image and publishes the release:

```
git tag v0.4.0 && git push origin v0.4.0
```

The version shown by the app comes from the tag. Running the workflow by hand from the Actions tab only
builds the image and keeps it as a workflow artifact.

## How it works

`Mouselet --daemon` is plain C that links only CoreFoundation and IOKit and speaks HID++ 2.0 to the mouse.
The settings window and the menu bar icon are one Objective-C file that loads AppKit at run time, so the
background service never pays for it. The parts talk through text files and Darwin notifications.

The full design, including the protocol details and the measurements behind each decision, is in
[docs/DESIGN.md](docs/DESIGN.md).

## Status

Early. Known gaps: button presses, gestures and reconnect after sleep have had little real-world testing.
Please open an issue with your mouse model if something does not work.

## License

MIT. See [LICENSE](LICENSE).
