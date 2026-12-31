# curuk - mouseless keyboard pointer and scroll

.POSIX:
.SUFFIXES:

VERSION   = 0.3.0
PREFIX    = /usr/local
BINDIR    = $(PREFIX)/bin

CC        = cc
PKG_CONFIG ?= pkg-config
CFLAGS    = -std=c11 -O2 -Wall -Wextra -Wpedantic \
            -Wmissing-prototypes -Wstrict-prototypes \
            -Wold-style-definition -Wshadow \
            -DCURUK_VERSION=\"$(VERSION)\"
LDFLAGS   =
LIBS      =

TARGET_OS ?= $(if $(filter Windows_NT,$(OS)),Windows,$(shell uname -s))
IPC_SRC = src/ipc.c
CURUK_WITH_WAYLAND ?= 0
CURUK_WITH_PORTAL ?= 0

ifeq ($(CURUK_WITH_WAYLAND),1)
  ifneq ($(TARGET_OS),Linux)
    $(error CURUK_WITH_WAYLAND=1 requires TARGET_OS=Linux)
  endif
  ifeq ($(CURUK_WITH_PORTAL),1)
    ifeq ($(shell $(PKG_CONFIG) --exists libportal gio-2.0 2>/dev/null; echo $$?),1)
      $(error CURUK_WITH_PORTAL=1 requires libportal and gio-2.0 (pkg-config libportal gio-2.0))
    endif
  endif
endif

ifeq ($(TARGET_OS), Windows)
  PLATFORM  = windows
  PLAT_SRCS = platform/windows/windows.c platform/windows/windows_hints.c \
              platform/windows/windows_shell.c
  IPC_SRC   = platform/windows/windows_ipc.c
  TARGET_TRIPLE := $(shell $(CC) -dumpmachine)
  WIN_MAJOR := 5
  WIN_MINOR := 2
  WIN_API   := 0x0501
  ifneq ($(filter i386-% i486-% i586-% i686-%,$(TARGET_TRIPLE)),)
    WIN_MINOR := 1
    CFLAGS += -march=i686 -mno-sse2
  else ifneq ($(filter aarch64-%,$(TARGET_TRIPLE)),)
    # Windows refuses to load an image marked subsystem 10.0 (0xC000007B); 6.2 is
    # the MSVC default for ARM64. WIN_API still sets the real minimum.
    WIN_MAJOR := 6
    WIN_MINOR := 2
    WIN_API   := 0x0A00
  endif
  CFLAGS    += -D_WIN32_WINNT=$(WIN_API) -DWINVER=$(WIN_API) -D__USE_MINGW_ANSI_STDIO=1
  LDFLAGS   += -static -s -Wl,--major-os-version,$(WIN_MAJOR),--minor-os-version,$(WIN_MINOR)
  LDFLAGS   += -Wl,--major-subsystem-version,$(WIN_MAJOR),--minor-subsystem-version,$(WIN_MINOR)
  LIBS      += -luser32 -lgdi32 -lpsapi -lcomctl32 -lshell32 -lole32 -luuid -ladvapi32
  # GUI-subsystem twin for Start Menu, sign-in and tray use: no console window.
  GUI_BIN   = curukw.exe
  EXE       = .exe
  PLAT_RES  = platform/windows/curuk.res.o
  WINDRES  ?= $(patsubst %gcc-win32,%,$(patsubst %gcc,%,$(patsubst %clang,%,$(notdir $(CC)))))windres

else ifeq ($(TARGET_OS), Darwin)
  PLATFORM  = macos
  PLAT_SRCS = platform/macos/macos.m \
              platform/macos/macos_hotkey.m \
              platform/macos/macos_hints.m \
              platform/macos/macos_shell.m
  CC        = clang
  CFLAGS   += -x objective-c
  LIBS     += -framework AppKit \
              -framework ApplicationServices \
              -framework Carbon \
              -framework CoreFoundation \
              -framework CoreGraphics \
              -framework CoreText \
              -weak_framework UserNotifications

else ifeq ($(TARGET_OS), Linux)
  ifeq ($(shell command -v $(PKG_CONFIG) >/dev/null 2>&1; echo $$?),1)
    $(error pkg-config is required. Install `pkgconf` or `pkg-config`)
  endif
  PLATFORM  = linux-x11
  PLAT_SRCS = platform/linux/x11/x11.c
  CFLAGS   += $(shell $(PKG_CONFIG) --cflags x11 xext xinerama cairo)
  LIBS     += $(shell $(PKG_CONFIG) --libs   x11 xext xinerama cairo xtst) -lm

  ifeq ($(CURUK_WITH_WAYLAND),1)
    PLATFORM  = linux
    CFLAGS   += -DCURUK_LINUX_DISPATCH
    PLAT_SRCS += platform/linux/platform.c \
                 platform/linux/wayland/wayland.c \
                 platform/linux/wayland/wayland_lifecycle.c
    PROTO_DIR = build/protocol
    XDG_SHELL_XML ?= $(shell p="$$( $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols 2>/dev/null )"; \
                     for c in "$$p/stable/xdg-shell/xdg-shell.xml" \
                              "/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml" \
                              "/usr/local/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml"; do \
                       [ -f "$$c" ] && { echo "$$c"; break; }; \
                     done)
    ifeq ($(XDG_SHELL_XML),)
      $(error wayland-protocols xdg-shell.xml not found; install wayland-protocols)
    endif
    PROTO_HDR = $(PROTO_DIR)/wlr-layer-shell-unstable-v1-client-protocol.h \
                $(PROTO_DIR)/wlr-virtual-pointer-unstable-v1-client-protocol.h \
                $(PROTO_DIR)/xdg-shell-client-protocol.h \
                $(PROTO_DIR)/xdg-output-unstable-v1-client-protocol.h \
                $(PROTO_DIR)/viewporter-client-protocol.h \
                $(PROTO_DIR)/fractional-scale-v1-client-protocol.h
    PROTO_SRC = $(PROTO_DIR)/wlr-layer-shell-unstable-v1-protocol.c \
                $(PROTO_DIR)/wlr-virtual-pointer-unstable-v1-protocol.c \
                $(PROTO_DIR)/xdg-shell-protocol.c \
                $(PROTO_DIR)/xdg-output-unstable-v1-protocol.c \
                $(PROTO_DIR)/viewporter-protocol.c \
                $(PROTO_DIR)/fractional-scale-v1-protocol.c
    CFLAGS   += $(shell $(PKG_CONFIG) --cflags wayland-client xkbcommon)
    CFLAGS   += -I$(PROTO_DIR)
    LIBS     += $(shell $(PKG_CONFIG) --libs   wayland-client xkbcommon)
    ifeq ($(CURUK_WITH_PORTAL),1)
      CFLAGS   += -DCURUK_WITH_PORTAL $(shell $(PKG_CONFIG) --cflags libportal gio-2.0)
      LIBS     += $(shell $(PKG_CONFIG) --libs   libportal gio-2.0)
      PLAT_SRCS += platform/linux/wayland/portal.c
    endif
  endif

else ifeq ($(TARGET_OS), FreeBSD)
  ifeq ($(shell command -v $(PKG_CONFIG) >/dev/null 2>&1; echo $$?),1)
    $(error pkg-config is required. Install `pkgconf`)
  endif
  PLATFORM  = freebsd-x11
  PLAT_SRCS = platform/linux/x11/x11.c
  CFLAGS   += $(shell $(PKG_CONFIG) --cflags x11 xext xinerama cairo)
  LIBS     += $(shell $(PKG_CONFIG) --libs   x11 xext xinerama cairo xtst) -lm

else ifeq ($(TARGET_OS), OpenBSD)
  ifeq ($(shell command -v $(PKG_CONFIG) >/dev/null 2>&1; echo $$?),1)
    $(error pkg-config is required. Install `pkgconf`)
  endif
  PLATFORM  = openbsd-x11
  PLAT_SRCS = platform/linux/x11/x11.c
  CFLAGS   += $(shell $(PKG_CONFIG) --cflags x11 xext xinerama cairo)
  LIBS     += $(shell $(PKG_CONFIG) --libs   x11 xext xinerama cairo xtst) -lm

else ifeq ($(TARGET_OS), NetBSD)
  ifeq ($(shell command -v $(PKG_CONFIG) >/dev/null 2>&1; echo $$?),1)
    $(error pkg-config is required. Install `pkgconf` or `pkgin`)
  endif
  PLATFORM  = netbsd-x11
  PLAT_SRCS = platform/linux/x11/x11.c
  CFLAGS   += $(shell $(PKG_CONFIG) --cflags x11 xext xinerama cairo)
  LIBS     += $(shell $(PKG_CONFIG) --libs   x11 xext xinerama cairo xtst) -lm

else
  $(error Unsupported platform: $(TARGET_OS))
endif

# Desktop integration for X11/Wayland systems; GTK adds tray, notifications, settings window.
CURUK_WITH_GTK ?= 0
ifneq ($(filter Linux FreeBSD OpenBSD NetBSD,$(TARGET_OS)),)
  PLAT_SRCS += platform/linux/shell_xdg.c
  ifeq ($(CURUK_WITH_GTK),1)
    ifneq ($(shell $(PKG_CONFIG) --exists gtk+-3.0 && echo yes),yes)
      $(error CURUK_WITH_GTK=1 requires GTK 3 (pkg-config gtk+-3.0))
    endif
    CFLAGS += -DCURUK_WITH_GTK $(shell $(PKG_CONFIG) --cflags gtk+-3.0)
    LIBS   += $(shell $(PKG_CONFIG) --libs gtk+-3.0)
  endif
endif

# Terminal settings editor. Off on Linux, where curses is an extra package.
CURUK_WITH_TUI ?= $(if $(filter Linux,$(TARGET_OS)),0,1)
ifeq ($(CURUK_WITH_TUI),1)
  CFLAGS += -DCURUK_WITH_TUI
  TUI_SRC = src/settings_tui.c
  ifeq ($(TARGET_OS),Linux)
    LIBS += -lncursesw
  else ifneq ($(TARGET_OS),Windows)
    LIBS += -lcurses
  endif
endif

SRCS = $(TUI_SRC) src/main.c src/log.c src/platform_draw.c src/config.c \
       src/ipc_parse.c src/ipc_command.c src/panel.c src/shell.c src/hotkey.c \
       $(IPC_SRC) $(PROTO_SRC) $(PLAT_SRCS)

OBJS = $(SRCS:.c=.o)
OBJS := $(OBJS:.m=.o) $(PLAT_RES)
DEPS = $(OBJS:.o=.d)

BIN  = curuk$(EXE)
TEST_BIN = build/tests/core_test$(EXE)

all: $(BIN) $(GUI_BIN)

ifeq ($(TARGET_OS), Darwin)
MACOS_INTEL_MIN ?= 10.6
MACOS_ARM64_MIN ?= 11.0
LIPO ?= /usr/bin/lipo
MACOS_HEADERS = $(wildcard src/*.h platform/macos/*.h)
# Snow Leopard keeps CoreText inside ApplicationServices. The modern SDK links
# the flat path, so rewrite the install name on the Intel slice only.
SNOW_CORETEXT = /System/Library/Frameworks/ApplicationServices.framework/Frameworks/CoreText.framework/Versions/A/CoreText
SNOW_CORETEXT_LINKED = /System/Library/Frameworks/CoreText.framework/Versions/A/CoreText

.PHONY: macos-universal
macos-universal: build/macos/curuk

build/macos/curuk: build/macos/curuk-x86_64 build/macos/curuk-arm64
	$(LIPO) -create $^ -output $@

build/macos/curuk-x86_64: $(SRCS) $(MACOS_HEADERS) Makefile
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -target x86_64-apple-macos$(MACOS_INTEL_MIN) \
		-Werror=unguarded-availability -Isrc $(LDFLAGS) -o $@ $(SRCS) $(LIBS)
	if otool -L $@ | grep -q '$(SNOW_CORETEXT_LINKED)'; then \
		install_name_tool -change '$(SNOW_CORETEXT_LINKED)' '$(SNOW_CORETEXT)' $@; \
	fi

build/macos/curuk-arm64: $(SRCS) $(MACOS_HEADERS) Makefile
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -target arm64-apple-macos$(MACOS_ARM64_MIN) \
		-Werror=unguarded-availability -Isrc $(LDFLAGS) -o $@ $(SRCS) $(LIBS)

# Menu-bar app bundle around the universal binary. Ad-hoc signed by default;
# pass CODESIGN_ID="Developer ID Application: ..." for a distributable build.
CODESIGN_ID ?= -
APP = build/macos/Curuk.app
APP_ID = $(shell sed -n 's/^\#define CURUK_APP_ID "\(.*\)"/\1/p' src/curuk.h)

.PHONY: macos-app
macos-app: $(APP)

$(APP): build/macos/curuk platform/macos/Info.plist.in platform/macos/Curuk.icns src/curuk.h
	rm -rf $@
	mkdir -p $@/Contents/MacOS $@/Contents/Resources
	cp build/macos/curuk $@/Contents/MacOS/curuk
	cp platform/macos/Curuk.icns $@/Contents/Resources/Curuk.icns
	sed -e 's/@VERSION@/$(VERSION)/g' -e 's/@APP_ID@/$(APP_ID)/g' \
		platform/macos/Info.plist.in > $@/Contents/Info.plist
	printf 'APPL????' > $@/Contents/PkgInfo
	plutil -lint $@/Contents/Info.plist
	codesign --force --sign '$(CODESIGN_ID)' $@
endif

$(BIN): $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

ifneq ($(GUI_BIN),)
$(GUI_BIN): $(OBJS)
	$(CC) $(LDFLAGS) -mwindows -o $@ $(OBJS) $(LIBS)
endif

ifeq ($(CURUK_WITH_WAYLAND),1)
$(PROTO_DIR):
	mkdir -p $(PROTO_DIR)

$(PROTO_DIR)/wlr-layer-shell-unstable-v1-client-protocol.h: protocols/wlr-layer-shell-unstable-v1.xml | $(PROTO_DIR)
	wayland-scanner client-header $< $@

$(PROTO_DIR)/wlr-layer-shell-unstable-v1-protocol.c: protocols/wlr-layer-shell-unstable-v1.xml | $(PROTO_DIR)
	wayland-scanner private-code $< $@

$(PROTO_DIR)/wlr-virtual-pointer-unstable-v1-client-protocol.h: protocols/wlr-virtual-pointer-unstable-v1.xml | $(PROTO_DIR)
	wayland-scanner client-header $< $@

$(PROTO_DIR)/wlr-virtual-pointer-unstable-v1-protocol.c: protocols/wlr-virtual-pointer-unstable-v1.xml | $(PROTO_DIR)
	wayland-scanner private-code $< $@

$(PROTO_DIR)/xdg-shell-client-protocol.h: $(XDG_SHELL_XML) | $(PROTO_DIR)
	wayland-scanner client-header $< $@

$(PROTO_DIR)/xdg-shell-protocol.c: $(XDG_SHELL_XML) | $(PROTO_DIR)
	wayland-scanner private-code $< $@

# Vendored protocols (protocols/*.xml); explicit rules above win where present.
$(PROTO_DIR)/%-client-protocol.h: protocols/%.xml | $(PROTO_DIR)
	wayland-scanner client-header $< $@

$(PROTO_DIR)/%-protocol.c: protocols/%.xml | $(PROTO_DIR)
	wayland-scanner private-code $< $@

platform/linux/wayland/wayland.o platform/linux/wayland/wayland_lifecycle.o platform/linux/wayland/portal.o: $(PROTO_HDR)
endif

RC_VERSION = $(subst .,$(comma),$(VERSION)),0
comma := ,
%.res.o: %.rc %.manifest platform/windows/curuk.ico
	$(WINDRES) -O coff -DCURUK_VERSION_RC=$(RC_VERSION) -DCURUK_VERSION_STR='\"$(VERSION)\"' -o $@ $<

%.o: %.c
	$(CC) $(CFLAGS) -MMD -MP -Isrc -c -o $@ $<

%.o: %.m
	$(CC) $(CFLAGS) -MMD -MP -Isrc -c -o $@ $<

clean:
	rm -f $(BIN) $(GUI_BIN) $(OBJS) $(DEPS) $(PROTO_HDR) $(PROTO_SRC) $(TEST_BIN)
	rm -rf build
	find src platform -type f \( -name '*.o' -o -name '*.d' \) -delete

DATADIR = $(PREFIX)/share
# OpenBSD looks for local pages in /usr/local/man only.
MANDIR = $(if $(filter OpenBSD,$(TARGET_OS)),$(PREFIX)/man,$(DATADIR)/man)
XDG_DATA = $(filter Linux FreeBSD OpenBSD NetBSD,$(TARGET_OS))

install: $(BIN)
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 $(BIN) $(DESTDIR)$(BINDIR)/$(BIN)
	install -d $(DESTDIR)$(MANDIR)/man1
	install -m 644 curuk.1 $(DESTDIR)$(MANDIR)/man1/curuk.1
ifneq ($(XDG_DATA),)
	install -d $(DESTDIR)$(DATADIR)/applications $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps \
	           $(DESTDIR)$(DATADIR)/icons/hicolor/48x48/apps $(DESTDIR)$(DATADIR)/icons/hicolor/256x256/apps
	install -m 644 platform/linux/org.curuk.Curuk.desktop $(DESTDIR)$(DATADIR)/applications/org.curuk.Curuk.desktop
	install -m 644 platform/linux/curuk.svg $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/curuk.svg
	install -m 644 platform/linux/curuk-48.png $(DESTDIR)$(DATADIR)/icons/hicolor/48x48/apps/curuk.png
	install -m 644 platform/linux/curuk-256.png $(DESTDIR)$(DATADIR)/icons/hicolor/256x256/apps/curuk.png
endif

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(BIN) $(DESTDIR)$(MANDIR)/man1/curuk.1
ifneq ($(XDG_DATA),)
	rm -f $(DESTDIR)$(DATADIR)/applications/org.curuk.Curuk.desktop \
	      $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/curuk.svg \
	      $(DESTDIR)$(DATADIR)/icons/hicolor/48x48/apps/curuk.png \
	      $(DESTDIR)$(DATADIR)/icons/hicolor/256x256/apps/curuk.png
endif

check:
	@./scripts/static-check.sh
	@if command -v cppcheck >/dev/null 2>&1; then \
		cppcheck --enable=all --std=c11 -Isrc $(SRCS); \
	else \
		echo "check: cppcheck not found, skipped"; \
	fi

deps-check:
	CURUK_TARGET_OS="$(TARGET_OS)" CURUK_CC="$(CC)" PKG_CONFIG="$(PKG_CONFIG)" \
		CURUK_WITH_WAYLAND="$(CURUK_WITH_WAYLAND)" CURUK_WITH_TUI="$(CURUK_WITH_TUI)" ./scripts/deps-check.sh

bench-latency-x11:
	./scripts/latency-bench-x11.sh -b ./curuk

perf-gate-x11:
	./scripts/latency-bench-x11.sh -b ./curuk -n 120 -t 200 --max-p95-ms 12 --max-avg-ms 10 --max-timeouts 2

quality-gate:
	+CURUK_MAKE="$(MAKE)" ./scripts/quality-gate.sh

audit-keys:
	@./scripts/keybinding-audit.sh example.toml

TEST_SRCS = tests/core_test.c src/config.c src/ipc_parse.c src/log.c src/platform_draw.c \
            src/panel.c src/ipc_command.c src/shell.c src/hotkey.c $(IPC_SRC)
TEST_HDRS = src/curuk.h src/shell.h src/config.h src/ipc_parse.h src/ipc.h src/ipc_command.c \
            src/log.h src/platform_draw.h src/panel.h src/hotkey.h

$(TEST_BIN): $(TEST_SRCS) $(TEST_HDRS)
	install -d build/tests
	$(CC) $(CFLAGS) -Isrc -o $@ $(TEST_SRCS) $(LDFLAGS) $(LIBS)

test: $(TEST_BIN)
	$(TEST_BIN)

ifeq ($(CURUK_WITH_PORTAL),1)
PORTAL_TEST = build/tests/portal_test
PORTAL_TEST_SRCS = tests/portal/portal_test.c platform/linux/wayland/portal.c \
                   src/log.c
$(PORTAL_TEST): $(PORTAL_TEST_SRCS) $(PROTO_HDR) Makefile
	install -d build/tests
	$(CC) $(CFLAGS) -Isrc -Iplatform/linux/wayland -I$(PROTO_DIR) -o $@ $(PORTAL_TEST_SRCS) $(LDFLAGS) $(LIBS)

test-portal: $(PORTAL_TEST)
	sh tests/portal/run.sh $(PORTAL_TEST)
endif

ci-local: quality-gate

.PHONY: all clean install uninstall deps-check bench-latency-x11 perf-gate-x11 quality-gate audit-keys check test test-portal ci-local

-include $(DEPS)
