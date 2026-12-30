#!/bin/sh
# Verify build dependencies and print OS-specific install hints.

set -eu

OS="${CURUK_TARGET_OS:-$(uname -s)}"
PKG_CONFIG="${PKG_CONFIG:-pkg-config}"
MISSING=0

have_cmd() {
	command -v "$1" >/dev/null 2>&1
}

require_cmd() {
	if ! have_cmd "$1"; then
		printf 'missing command: %s\n' "$1" >&2
		MISSING=1
	fi
}

require_pkg() {
	if ! "$PKG_CONFIG" --exists "$1"; then
		printf 'missing pkg-config module: %s\n' "$1" >&2
		MISSING=1
	fi
}

print_hints() {
	case "$OS" in
	Linux)
		cat <<'EOF'
Install hints:
  Arch:   pacman -S pkgconf libx11 libxext libxinerama libxtst cairo (Wayland: wayland wayland-protocols libxkbcommon; portal: libportal; terminal settings: ncurses)
  Debian: apt install pkg-config libx11-dev libxext-dev libxinerama-dev libxtst-dev libcairo2-dev (Wayland: libwayland-dev wayland-protocols libxkbcommon-dev; portal: libportal-dev; terminal settings: libncurses-dev)
EOF
		;;
	FreeBSD)
		cat <<'EOF'
Install hints (FreeBSD):
  pkg install gmake pkgconf libX11 libXext libXinerama libXtst cairo
EOF
		;;
	OpenBSD)
		cat <<'EOF'
Install hints (OpenBSD):
  pkg_add gmake pkgconf libX11 libXext libXinerama libXtst cairo
EOF
		;;
	NetBSD)
		cat <<'EOF'
Install hints (NetBSD):
  pkgin install gmake pkgconf libX11 libXext libXinerama libXtst cairo
EOF
		;;
	Windows)
		printf '%s\n' 'Install MinGW-w64, then pass CC=i686-w64-mingw32-gcc or CC=x86_64-w64-mingw32-gcc (ARM64: CC=aarch64-w64-mingw32-clang).'
		;;
	Darwin)
		cat <<'EOF'
Install hints (macOS):
  xcode-select --install
EOF
		;;
	*)
		cat <<EOF
Unsupported OS for dependency hints: $OS
EOF
		;;
	esac
}

case "$OS" in
Linux|FreeBSD|OpenBSD|NetBSD)
	require_cmd "$PKG_CONFIG"
	if [ "${CURUK_WITH_WAYLAND:-0}" = 1 ]; then
		require_cmd wayland-scanner
	fi
	if [ "$MISSING" -eq 0 ]; then
		require_pkg x11
		require_pkg xext
		require_pkg xinerama
		require_pkg xtst
		require_pkg cairo
		if [ "$OS" = Linux ] && [ "${CURUK_WITH_TUI:-0}" = 1 ]; then require_pkg ncursesw; fi
		if [ "${CURUK_WITH_WAYLAND:-0}" = 1 ]; then
			require_pkg wayland-client
			require_pkg xkbcommon
			if [ "${CURUK_WITH_PORTAL:-0}" = 1 ]; then
				require_pkg libportal
				require_pkg gio-2.0
			fi
		fi
	fi
	;;
Windows)
	if ! ${CURUK_CC:-gcc} -dumpmachine | grep -Eq '(mingw32|windows-gnu)$'; then
		printf '%s\n' 'Windows builds require a compiler targeting MinGW-w64.' >&2
		MISSING=1
	fi
	;;
Darwin)
	if ! xcode-select -p >/dev/null 2>&1; then
		printf 'missing Xcode Command Line Tools (xcode-select)\n' >&2
		MISSING=1
	fi
	;;
*)
	printf 'unsupported OS: %s\n' "$OS" >&2
	MISSING=1
	;;
esac

if [ "$MISSING" -ne 0 ]; then
	print_hints >&2
	exit 1
fi

printf 'dependency check passed for %s\n' "$OS"
