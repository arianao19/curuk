# curuk

Point, click, drag and scroll from the keyboard, on Windows, macOS, Linux and BSD.

Press `Alt+;` (`Option+;` on macOS). A 5x4 grid covers the screen. Type the letter of the cell you want, repeat until the crosshair is on the target, then press Enter.

```
q w e r t
a s d f g
z x c v b
n u i o p
```

## Why

I wanted to keep my hands on the keyboard, partly for speed and partly to give my mouse hand a rest. I also wanted the same tool, with the same keys, on every machine I use, including old ones: the build targets go back to Windows XP and Mac OS X 10.6. And I wanted it small: plain C and Objective-C on native APIs, with no bundled runtime.

## Keys

| Key | Action |
| --- | --- |
| grid letter | zoom into that cell |
| Enter / `m` / `y` | left click / right click / double-click |
| `;` | left click and keep the grid open for the next one |
| `.` | repeat the last click or drag at the same point; no letter needed |
| `h` `j` `k` `l` or arrows | move the pointer: tap for one pixel, hold to glide |
| Shift + those | scroll that way; Page Up / Page Down also work |
| `1`-`99` | count for the next move or scroll: `20l`, `5` Shift+`j` |
| Tab | mark the start of a drag; pick the end, then Enter |
| Space | next display (not on Wayland) |
| Backspace / Esc | undo one letter / close |

Keys work by position, and the grid shows what your own layout prints on them, so its shape is the same on QWERTY, Dvorak, AZERTY, Russian or Arabic. The keys above are named as on a US keyboard.

Clicks need a letter or a move first. Letters only aim: the real pointer stays put until you move, click, drag or scroll.

## Install

### macOS and Linux

Install the latest release on macOS (Intel or Apple Silicon) or glibc Linux
(x86_64 or ARM64) with one command:

```sh
curl --proto '=https' --proto-redir '=https' -fsSL https://raw.githubusercontent.com/arianao19/curuk/main/install.sh | sh
```

To read the script before it runs:

```sh
curl --proto '=https' --proto-redir '=https' -fsSLO https://raw.githubusercontent.com/arianao19/curuk/main/install.sh
less install.sh
sh install.sh
```

The installer verifies the release checksum and installs `curuk` in
`~/.local/bin`. Add that directory to your PATH, then run `curuk --version`.
Set `CURUK_INSTALL_DIR` to an absolute path to choose another directory.
Linux requires glibc 2.34 or newer and the runtime libraries for X11, Cairo,
GTK 3, Wayland and xkbcommon.

### Windows

Paste this line into PowerShell on Windows with `curl.exe`:

```powershell
$script = curl.exe -fsSL --proto "=https" --proto-redir "=https" https://raw.githubusercontent.com/arianao19/curuk/main/install.ps1 | Out-String; if ($LASTEXITCODE -eq 0) { & ([scriptblock]::Create($script)) }
```

The installer chooses the x86, x64, or ARM64 ZIP, checks its SHA-256 digest,
and installs `curuk.exe` and `curukw.exe` in `%LOCALAPPDATA%\Programs\Curuk`.
Run `& "$env:LOCALAPPDATA\Programs\Curuk\curuk.exe" --version` to check it.
Set `CURUK_INSTALL_DIR` to choose another directory. If your Windows version
lacks PowerShell 5.1 or `curl.exe`, download the ZIP from [Releases](https://github.com/arianao19/curuk/releases).

For BSD and other targets, build from source below.

## Build

```sh
make deps-check
make
sudo make install    # /usr/local/bin/curuk
```

Use `gmake` on BSD. Other targets:

| Target | Command |
| --- | --- |
| macOS app | `make macos-app`, then drag `build/macos/Curuk.app` to Applications |
| Wayland | `make clean && make CURUK_WITH_WAYLAND=1` |
| Linux tray and settings window | `make CURUK_WITH_GTK=1` |
| Linux terminal settings (needs ncurses) | `make CURUK_WITH_TUI=1` |
| Windows, from MinGW-w64 | `make TARGET_OS=Windows CC=x86_64-w64-mingw32-gcc` |

macOS asks for Accessibility permission. The app is ad-hoc signed, so a rebuilt copy needs that permission again. [HOWTO.md](HOWTO.md) lists the packages for each system.

## Use

```sh
curuk             # start the daemon
curuk panel       # open or close the grid
curuk settings --tui  # edit curuk.toml in the terminal
curuk settings    # hotkey, scroll step, excluded apps, start at login
curuk scroll 0 -3
curuk quit
```

Settings live in one TOML file; see [example.toml](example.toml). On Wayland, bind `curuk panel` to a key in your compositor, because apps cannot register global hotkeys there.

## Status

Version 0.3.0. On each system below, a click logger checked click, right click, double-click, drag, scroll, `;`, `.` and counts at the exact pixel, unless noted.

| System | Tested on |
| --- | --- |
| macOS (Apple Silicon) | real machine |
| Mac OS X 10.6.8 | virtual machine |
| Windows 11 | real PC, 5120x2880 at 200% |
| Windows XP | virtual machine |
| Linux X11 | Xvfb and Xorg, including two displays |
| Linux Wayland | headless Sway and Labwc: click, scroll, `;`, `.` and counts |
| GNOME 50, KDE Plasma 6 (portal build) | virtual machines; one button release was lost once on KDE and did not recur in over 100 clicks |
| FreeBSD 15, OpenBSD 8, NetBSD 11 | X11 checks under Xvfb |

Keyboard layouts, including Dvorak and Russian, were tested on each of these.

Known limits:

- A keyboard that does Dvorak or Colemak in its own firmware looks like QWERTY to the computer: labels stay correct, but the cells do not line up with the keys. Set the layout in the operating system instead.
- Wayland needs `zwlr_layer_shell_v1` and `zwlr_virtual_pointer_manager_v1`, or the RemoteDesktop portal in a build with `CURUK_WITH_PORTAL=1`.
- X11 without a compositor cannot dim the screen behind the grid. Labels and lines still show.
- Horizontal scroll needs Windows Vista or newer.

## Tests

```sh
make test            # core tests
make quality-gate    # clean build, core tests, static checks, cppcheck if installed
xvfb-run -a -s '-screen 0 800x600x24' sh scripts/smoke-x11.sh
sh scripts/smoke-wayland.sh
xvfb-run -a -s '-screen 0 800x600x24' sh tests/x11/layouts.sh
```

The config and IPC parsers have a libFuzzer harness in `tests/fuzz`.

## Layout

| Path | Contents |
| --- | --- |
| `src/` | grid, config, IPC and CLI, shared by every system |
| `platform/` | one backend each for macOS, Windows, X11 and Wayland |
| `protocols/` | vendored Wayland protocol files, under their own licences |
| `tests/`, `scripts/` | tests, smoke runs and checks |

## Inspiration

- [keynav](https://github.com/jordansissel/keynav)
- [warpd](https://github.com/rvaiya/warpd)
- [Mouseless](https://mouseless.click)
- [Homerow](https://www.homerow.app)
- [Neru](https://github.com/y3owk1n/neru)

## License

[MIT](LICENSE), by [arianao19](https://github.com/arianao19).
