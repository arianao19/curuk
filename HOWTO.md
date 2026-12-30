# curuk HOWTO

## 1. Purpose

curuk is a keyboard-driven mouse pointer and scroll daemon for desktop windows.

Core model:

1. One global hotkey (default `alt+;`, Option+; on macOS) or `curuk panel` opens a 5x4 grid over the whole display under the cursor; on Wayland the grid covers the chosen output.
2. Each letter (`qwert asdfg zxcvb nuiop`, row-major, case-insensitive) selects one of 20 regions; the active region is redrawn with the same 20 labels. Repeat until the aim crosshair sits on the target. `h`, `j`, `k`, `l` are reserved for moving. Keys are matched by position and named here as on a US keyboard; the labels show what your layout prints on them. If a label cannot be shown, the US letter appears. The hotkey is the key that prints its character, or its US position if none does.
3. `h`/`j`/`k`/`l` or the arrows move the pointer: one pixel per tap, and a held key glides. Backspace undoes one letter; Enter clicks the aim after a letter or a move; Esc exits.
4. Shift with a movement key scrolls that way at the crosshair, including before any letter. Letters only aim; the pointer goes to the aim when a move, scroll or click is sent, and the display/output is re-validated first.

## 2. Platform Support

- Linux (X11 backend by default; native Wayland is opt-in and experimental)
- macOS (Intel x86-64 and Apple Silicon)
- Windows (x86, x86-64, and ARM64, native Win32)
- BSD (FreeBSD/OpenBSD/NetBSD via X11 backend)

## 3. Install Dependencies

### Linux

```sh
# Arch
pacman -S pkgconf libx11 libxext libxinerama libxtst cairo

# Debian/Ubuntu
apt install pkg-config libx11-dev libxext-dev libxinerama-dev libxtst-dev libcairo2-dev
```

### BSD

```sh
# FreeBSD
pkg install gmake pkgconf libX11 libXext libXinerama libXtst cairo
# OpenBSD
pkg_add gmake pkgconf libX11 libXext libXinerama libXtst cairo
# NetBSD
pkgin install gmake pkgconf libX11 libXext libXinerama libXtst cairo
```

### macOS

```sh
xcode-select --install
```

Use a current Apple SDK to build legacy macOS binaries. The Intel deployment target is Mac OS X 10.6 for the universal build; `make macos-universal` rewrites the Intel slice's CoreText install name to the Snow Leopard location (`/System/Library/Frameworks/ApplicationServices.framework/Frameworks/CoreText.framework/Versions/A/CoreText`).

### Windows

Use MinGW-w64 with MSVCRT for the XP-targeted build.

```sh
make TARGET_OS=Windows CC=i686-w64-mingw32-gcc deps-check
make TARGET_OS=Windows CC=i686-w64-mingw32-gcc
```

Use `x86_64-w64-mingw32-gcc` for x64 and `aarch64-w64-mingw32-clang` (LLVM-MinGW UCRT) for ARM64. Horizontal wheel scroll requires Vista or newer; on XP only vertical scroll is sent.

## 4. Build and Install

```sh
make deps-check
make
sudo make install
```

Universal macOS binary:

```sh
make -j2 macos-universal
lipo -archs build/macos/curuk
```

Default install target: `/usr/local/bin/curuk`. On Linux/BSD `make install` also installs `share/applications/org.curuk.Curuk.desktop` and the hicolor icons.

Desktop builds:

- macOS: `make macos-app` builds `build/macos/Curuk.app` (universal, 10.6+, ad-hoc signed; `CODESIGN_ID=...` for a real identity). Drag it to Applications; it runs as a menu bar app (no Dock icon).
- Windows: the build makes `curuk.exe` (console, for the terminal) and `curukw.exe` (no console, for Start Menu and sign-in). `curuk install` adds a Start Menu shortcut to `curukw.exe`; `curuk uninstall` removes it and the sign-in entry.
- Linux/BSD: `make CURUK_WITH_GTK=1` (needs GTK 3) adds the tray icon (StatusNotifierItem: KDE, Xfce, Cinnamon, MATE, LXQt, Budgie; GNOME needs the AppIndicator extension), notifications and the settings window. Without it `curuk settings` prints the config path and keys. `curuk install` puts a launcher entry and icon under `~/.local/share` for builds that skip `make install`.
- Icons come from `scripts/make-icons.py` (stdlib only); the generated files are committed.

## 5. Configure

Default config locations:

- Linux/BSD: `~/.config/curuk/curuk.toml`
- macOS: `~/Library/Application Support/curuk/curuk.toml`
- Windows: `%APPDATA%\Curuk\curuk.toml`

Options: `[keybindings] open` (default `"alt+;"`), `[general] scroll_step` (1-64, default 3), `[general] excluded_apps`, `[general] tray` and `[general] notify` (`true`/`false`, default `true`). `open` is one key after any of `ctrl`, `alt` (`option`), `shift` and `super` (`cmd`, `win`); an unknown name is refused. The key is a character, `f1` to `f12`, `space`, `enter`, `escape`, `tab`, `backspace` or an arrow (`up`, `down`, `left`, `right`); X11 also takes keysym names such as `Print`. Old keybinding, saved-action and marks settings are ignored.

Edit the file by hand or with `curuk settings`, then `curuk reload` (the settings window does it on Save). A config with errors is not applied, and at start it keeps the grid closed until it is fixed, because `excluded_apps` may be incomplete; a hotkey that another app holds keeps the old one. Each raises a notification when `notify = true`. Start at login is a settings checkbox: LaunchAgent on macOS, `HKCU\...\Run` on Windows, `~/.config/autostart` on Linux/BSD.

`open` left unset keeps the default `alt+;`. `open = ""` explicitly disables the daemon-owned global hotkey on macOS, Windows, X11 and Wayland; the daemon and `curuk panel` keep working, and no alternate chord is selected for you.

Hotkey collisions (desktop daemon only; the BIOS/UEFI itself is unaffected):

- Default `alt+;`: shadows Excel "visible cells", Emacs `comment-dwim` and the macOS `…` character while the daemon runs. macOS reads the physical ANSI `;` key.
- macOS + VoiceOver, if you choose `ctrl+alt+space`: `Control+Option+Space` is VoiceOver's VO+Space chord (activate focused item) and may conflict with the daemon; there is no guaranteed precedence when VoiceOver is enabled, so the grid may not open and the hotkey registration can fail. Set `open = ""` and bind an OS shortcut via an Automator Quick Action or an existing shortcut launcher to run `curuk panel`; App Shortcuts alone cannot run an arbitrary CLI. Registration failure or an empty value logs a warning and still starts IPC.
- Windows: some apps reserve chords such as `Win+Space` (input language) or IME chords. If registration fails, the daemon logs a warning, keeps the keyboard hook and IPC running, and `curuk panel` or a desktop shortcut to `curuk.exe panel` works. While the grid is open, the configured chord also dismisses it (same as Esc); with `open = ""` there is no daemon chord to dismiss.
- X11/BSD: an existing window manager grab on the chord makes `XGrabKey` fail; the daemon logs a warning and `curuk panel` still works. If another program holds the whole keyboard, `curuk panel` waits up to a second for it, then gives up with a notification instead of showing a grid that ignores keys. With `open = ""` no key is grabbed.
- Wayland: there is never a daemon grab; bind `curuk panel` in the compositor (with or without `open`).
- If the daemon already runs: `curuk panel` opens or toggles the grid, and `curuk quit` stops it; an OS shortcut can run either.

## 6. Start and Stop

```sh
curuk              # daemon; started again from a launcher it opens settings instead
curuk --no-tray    # daemon without the tray icon for this run
curuk settings     # settings window (one per session)
curuk reload       # re-read the config file
curuk quit
```

## 7. Grid and Scroll

Open with the hotkey or `curuk panel`. Opening again while visible closes the grid.

- `q w e r t` / `a s d f g` / `z x c v b` / `n u i o p` pick a cell in the active region, row-major; the active region becomes that cell and the labels redraw there.
- `h`/`j`/`k`/`l` or the arrows move the crosshair and the real pointer, anywhere in the grid. A tap is one pixel. A key held longer than 0.2 s glides: slow at first, then faster, about 1.5 s across any display; two keys go diagonally, and the letters hide until the key is released. Leaving the chosen cell brings the whole grid back.
- Enter moves the real pointer to the displayed crosshair and clicks the left button, after a letter or a move.
- `m` right-clicks (opens a context menu) and `y` double-clicks at the same crosshair, after a letter or a move; both close the grid and pass the same scope check as Enter. Middle click is not bound in the grid; use `curuk middle_click`.
- Backspace undoes the last letter (and its aim); moves inside the cell do not consume the undo stack.
- Shift+`h`/`j`/`k`/`l` or Shift+arrows scroll left/down/up/right at the crosshair by `scroll_step`; Page Up and Page Down (fn+Up/Down on a MacBook) scroll vertically. They never click and do not close the grid; the crosshair stays where it was. The application does not see the Shift.
- `;` left-clicks at the crosshair, after a letter or a move, and starts over with the grid still open. `.` repeats the last click, right click, double-click or drag at the same screen point and closes; it needs no letter and does nothing before the first action or when that point is off every display.
- Digits set a count (up to 99) for the next move or scroll: `20l` moves 20 pixels, `5` then Shift+`j` scrolls five steps. Any other key drops the count.
- Drag: pick the start with a letter, press Tab to anchor it (the grid resets so the drop can be anywhere; Space first for another display), pick the drop with letters, then press Return to emit one left-button drag from the anchor to the drop. Esc cancels.
- Space restarts the grid on the next display (macOS, Windows, X11/BSD; no-op with one display and on Wayland).
- Esc closes the grid without moving the pointer. Holding it does not repeat into the app behind.
- Before any click or scroll the display (or Wayland output) is re-checked; if its bounds changed, or an app in `excluded_apps` took focus, the grid closes and nothing is sent. Other focus changes do not cancel.

The grid covers the display under the cursor, including the menu bar, taskbar and Dock, and works with no focused window; the initial aim is the cursor. The screen behind it is dimmed 50% and thin lines mark the cells, the same on every system. X11 without a compositor cannot dim: there only the labels and lines are drawn over the live screen. On Wayland the grid covers the chosen output.

## 8. IPC Usage

Commands:

```sh
curuk panel
curuk move 960 540
curuk left_click
curuk right_click
curuk middle_click
curuk double_click
curuk scroll 0 -3
curuk quit
```

Scroll directions are logical: `dx > 0` is right, `dy > 0` is down on every backend. On Unix the socket is `$XDG_RUNTIME_DIR/curuk.sock` (absolute only); without it, macOS uses the per-user temp dir (`getconf DARWIN_USER_TEMP_DIR`) and other systems `/tmp/curuk-<uid>/curuk.sock`, in a directory only you can access (0700). It is created owner-only (0600). On Windows use `curuk.exe <command>`.

## 9. Validation and Quality Gates

```sh
make test
make check
make quality-gate
cat build/quality-report.txt
```

Report schema: `quality_gate_version`, `timestamp_utc`, `deps_check`, `build`, `tests`, `static_check`, `cppcheck`, `wayland_build`, `quality_gate_result`.

Headless smoke tests on Linux:

```sh
sh scripts/smoke-x11.sh
make clean
make -j2 CURUK_WITH_WAYLAND=1
sh scripts/smoke-wayland.sh
```

The X11 smoke uses Xvfb, xauth, xdotool, xprop, xev and xmessage: it checks that q does not move the pointer, j delivers Button5 (wheel down) at the fixture, and Return delivers Button1. The Wayland smoke uses headless Sway (the default) or `sh scripts/smoke-wayland.sh labwc` for Labwc, plus wtype: it checks no motion/axis/button before an action, a positive vertical axis for j, and motion then Button1 for Return.

## 10. Wayland (Opt-in)

Install `wayland-scanner`, the Wayland client headers, `wayland-protocols`, and xkbcommon headers; keep the X11 dependencies. Clean before switching variants.

```sh
make clean
make CURUK_WITH_WAYLAND=1
```

`CURUK_BACKEND=wayland` or `CURUK_BACKEND=x11` selects explicitly. Wayland has no global hotkey: bind `curuk panel` in the compositor.

Native Wayland needs `zwlr_layer_shell_v1` and `zwlr_virtual_pointer_manager_v1`; support is by protocol, not compositor name. Sway and Labwc 0.8.3 pass the headless click and scroll test. Hyprland, Wayfire and niri should fit but are untested.

GNOME and KDE Plasma lack the virtual-pointer protocol. For them, build with `make CURUK_WITH_WAYLAND=1 CURUK_WITH_PORTAL=1` (needs libportal): input then goes through the XDG RemoteDesktop portal, which asks for consent. This route supports one display at position 0,0. An earlier build (2026-12-22) was tested this way on GNOME 50 and KDE Plasma 6.6.

## 11. Troubleshooting

- Dependency check fails: run `make deps-check` and install the missing packages.
- IPC fails: start the daemon and check the socket path/permissions.
- X11 issues: verify `DISPLAY` and XTest. AT-SPI control enumeration is retired; none is needed.

## 12. Logging

```sh
CURUK_LOG=debug curuk
```

Levels: `debug`, `info`, `warn`, `error`, `none`.

## Publishing release binaries

After updating `VERSION` in the Makefile, push the matching stable version tag
(for example, `v0.3.0` for `VERSION = 0.3.0`). CI tests the tagged source before
publishing the following assets to the corresponding GitHub Release:

- `curuk-linux-x86_64` and `curuk-linux-aarch64` (glibc, X11, Wayland, GTK 3)
- `curuk-macos-universal` (Intel and Apple Silicon)
- `curuk-macos-app.zip` (`Curuk.app` for Applications, ad-hoc signed: allow the first
  start in System Settings > Privacy & Security)
- `curuk-windows-{i686,x86_64,aarch64}.zip` (console and windowed executables)
- `SHA256SUMS` for all seven downloads

Unix downloads are raw executable files. Set the executable bit after a manual
download. BSD users can build from source using the instructions above.
