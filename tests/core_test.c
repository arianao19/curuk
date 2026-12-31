#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include "curuk.h"
#include "config.h"
#include "ipc.h"
#include "hotkey.h"
#include "ipc_parse.h"
#include "keys.h"
#include "panel.h"
#include "platform_draw.h"
#include "shell.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#endif
#include <time.h>
#include <unistd.h>

#ifdef _WIN32
#include <windows.h>
#endif

const struct platform_ops *g_ops = NULL;
Config g_cfg;
Mode g_mode = MODE_IDLE;

static CurukScope scope_state;
static Point pointer_state;
static bool scope_present;
static int moves, clicks, scrolls, dclicks, drags;
static double last_move_x = -1, last_move_y = -1;
static double last_drag_x0 = -1, last_drag_y0 = -1, last_drag_x1 = -1, last_drag_y1 = -1;
static bool drag_ok = true;
static int drag_failures;
static double last_click_x = -1, last_click_y = -1;
static double last_dclick_x = -1, last_dclick_y = -1;
static MouseBtn last_btn;
static double last_dx, last_dy;
static int grabs, releases, shows, hides;
static bool frontmost;
static Rect screen_state;

static void mock_move(double x, double y)
{
    moves++;
    pointer_state = (Point){ x, y };
    last_move_x = x;
    last_move_y = y;
}
static void mock_position(Point *p) { *p = pointer_state; }
static void mock_click(MouseBtn b, double x, double y)
{
    clicks++;
    last_btn = b;
    last_click_x = x;
    last_click_y = y;
    /* Native click lands at the supplied point without a separate move. */
    pointer_state = (Point){ x, y };
    last_move_x = x;
    last_move_y = y;
}
static void mock_dclick(double x, double y)
{
    dclicks++;
    last_dclick_x = x;
    last_dclick_y = y;
    pointer_state = (Point){ x, y };
    last_move_x = x;
    last_move_y = y;
}
static void mock_scroll(double dx, double dy)
{
    scrolls++;
    last_dx = dx;
    last_dy = dy;
}
static bool mock_drag(double x0, double y0, double x1, double y1)
{
    drags++;
    last_drag_x0 = x0;
    last_drag_y0 = y0;
    last_drag_x1 = x1;
    last_drag_y1 = y1;
    pointer_state = (Point){ x1, y1 };
    if (!drag_ok)
        drag_failures++;
    return drag_ok;
}
static void mock_acquire(void) { grabs++; }
static void mock_release(void) { releases++; }
static Rect shown_screen;
static void mock_show(Rect r) { shown_screen = r; shows++; }
static void mock_hide(void) { hides++; }
static bool mock_frontmost(void) { return frontmost; }
static int draws;
static void mock_draw(Rect r) { draws++; panel_draw(r); }
static bool mock_scope(CurukScope *scope)
{
    if (!scope_present)
        return false;
    *scope = scope_state;
    return true;
}
static Point screen_at;
static void mock_screen(Point at, Rect *r) { screen_at = at; *r = screen_state; }

static int rebinds, notifies, tray_shows;
static bool rebind_ok = true, tray_state = true;
static char bound[KEY_MAX], last_notify[256];
static bool mock_rebind(const char *keys)
{
    rebinds++;
    if (!rebind_ok && strcmp(keys, bound) != 0)
        return false;
    snprintf(bound, sizeof bound, "%s", keys);
    return true;
}
static void mock_notify(const char *title, const char *body)
{
    notifies++;
    snprintf(last_notify, sizeof last_notify, "%s|%s", title, body);
}
static void mock_tray_show(bool show) { tray_shows++; tray_state = show; }

static const struct platform_ops test_ops = {
    .mouse_move = mock_move,
    .mouse_position = mock_position,
    .mouse_click = mock_click,
    .mouse_dclick = mock_dclick,
    .mouse_scroll = mock_scroll,
    .mouse_drag = mock_drag,
    .panel_acquire = mock_acquire,
    .panel_release = mock_release,
    .panel_show = mock_show,
    .panel_hide = mock_hide,
    .panel_draw = mock_draw,
    .panel_frontmost = mock_frontmost,
    .panel_scope = mock_scope,
    .scope_is_output = true,
    .screen_bounds = mock_screen,
    .rebind = mock_rebind,
    .notify = mock_notify,
    .tray_show = mock_tray_show,
};

static const char *KEYS = PANEL_KEYS;
static const char *WANT_KEYS = "qwertasdfgzxcvbnuiop";

static void
reset(void)
{
    memset(&scope_state, 0, sizeof scope_state);
    snprintf(scope_state.app, sizeof scope_state.app, "demo.app");
    scope_state.pid = 7;
    scope_state.identity = 3;
    scope_state.x = 100;
    scope_state.y = 100;
    scope_state.w = 400;
    scope_state.h = 300;
    scope_present = true;
    /* Cursor outside the window so the initial aim is the window centre. */
    pointer_state = (Point){ 700, 500 };
    moves = clicks = scrolls = dclicks = drags = 0;
    last_drag_x0 = last_drag_y0 = last_drag_x1 = last_drag_y1 = -1;
    drag_ok = true;
    drag_failures = 0;
    last_move_x = last_move_y = -1;
    last_click_x = last_click_y = -1;
    last_dclick_x = last_dclick_y = -1;
    last_btn = MOUSE_LEFT;
    last_dx = last_dy = 0;
    grabs = releases = shows = hides = 0;
    draws = 0;
    frontmost = true;
    screen_state = (Rect){ 0, 0, 800, 600 };
    config_defaults(&g_cfg);
    panel_init();
    g_ops = &test_ops;
    g_mode = MODE_IDLE;
}

static void
press(const char *keys)
{
    for (; *keys; keys++)
        panel_key((unsigned char)*keys);
}

static bool
rect_holds(Rect outer, double x, double y, double w, double h)
{
    return outer.x <= x && outer.y <= y && outer.x + outer.w >= x + w && outer.y + outer.h >= y + h;
}

static void
assert_mouse_untouched(void)
{
    assert(moves == 0 && clicks == 0 && scrolls == 0);
    assert(pointer_state.x == 700 && pointer_state.y == 500 && frontmost);
}

static void
test_config(void)
{
    char path[512];
    reset();
    assert(strcmp(g_cfg.kb_open, "alt+;") == 0);
    assert(g_cfg.scroll_step == 3);
#ifdef _WIN32
    char dir[MAX_PATH];
    DWORD n = GetTempPathA(MAX_PATH, dir);
    assert(n > 0 && n < MAX_PATH);
    assert(GetTempFileNameA(dir, "cur", 0, path) != 0);
    FILE *f = fopen(path, "w");
    assert(f);
#else
    strcpy(path, "/tmp/curuk-core-cfg-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f);
#endif
    fputs("[keybindings]\nopen = \"ctrl+alt+p\"\nactivate = \"ctrl+alt+a\"\n"
          "[scroll]\nstep = 99\n[general]\nscroll_step = 7\n"
          "excluded_apps = [\"demo.app\"]\n", f);
    assert(fclose(f) == 0);
    assert(config_load(&g_cfg, path));
    assert(strcmp(g_cfg.kb_open, "ctrl+alt+p") == 0);
    assert(g_cfg.scroll_step == 7);
    assert(config_is_excluded_app(&g_cfg, "DEMO.APP"));
    assert(config_is_excluded_app(&g_cfg, "c:\\tools\\demo.app"));
    assert(config_is_excluded_app(&g_cfg, "/opt/x/Demo.app"));
    assert(!config_is_excluded_app(&g_cfg, "c:\\tools\\demo.app2"));
    assert(!config_is_excluded_app(&g_cfg, "c:\\tools\\"));
    remove(path);

    reset();
    strcpy(path, "/tmp/curuk-core-cfg-XXXXXX");
#ifndef _WIN32
    fd = mkstemp(path);
    assert(fd >= 0);
    f = fdopen(fd, "w");
#else
    assert(GetTempFileNameA(dir, "cur", 0, path) != 0);
    f = fopen(path, "w");
#endif
    assert(f);
    fputs("[keybindings]\nopen = \"\"\n", f);
    assert(fclose(f) == 0);
    assert(config_load(&g_cfg, path));
    assert(g_cfg.kb_open[0] == '\0');
    remove(path);
}

/* Fresh empty directory under the system temp dir. */
static void
temp_dir(char *out, size_t size)
{
#ifdef _WIN32
    char base[MAX_PATH];
    DWORD n = GetTempPathA(MAX_PATH, base);
    assert(n > 0 && n < MAX_PATH);
    snprintf(out, size, "%scuruk-core-%lu", base, (unsigned long)GetCurrentProcessId());
    assert(CreateDirectoryA(out, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
#else
    snprintf(out, size, "/tmp/curuk-core-set-XXXXXX");
    assert(mkdtemp(out) != NULL);
#endif
}

static void
write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fputs(text, f) >= 0);
    assert(fclose(f) == 0);
}

static void
assert_text(const char *path, const char *want)
{
    static char got[4096];
    FILE *f = fopen(path, "rb");
    assert(f);
    size_t n = fread(got, 1, sizeof got - 1, f);
    fclose(f);
    got[n] = '\0';
#ifdef _WIN32
    /* New files get CRLF on Windows; compare LF-only expectations without CR. */
    if (!strchr(want, '\r')) {
        size_t j = 0;
        for (size_t i = 0; i < n; i++)
            if (got[i] != '\r')
                got[j++] = got[i];
        got[j] = '\0';
    }
#endif
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "config text mismatch\n--- got\n%s--- want\n%s---\n", got, want);
        assert(0);
    }
}

static bool
exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

static void
test_config_write(void)
{
    char q[64];
    assert(config_quote("a\"b\\c\td", q, sizeof q) && strcmp(q, "\"a\\\"b\\\\c\\td\"") == 0);
    assert(!config_quote("bell\a", q, sizeof q));
    assert(!config_quote("0123456789", q, 12) && config_quote("012345678", q, 12));

    char dir[512], path[600], tmp[620], sub[600];
    temp_dir(dir, sizeof dir);
    snprintf(path, sizeof path, "%s/curuk.toml", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    write_text(path, "# top comment\n[keybindings]\nopen = \"ctrl+alt+space\" # chord\n\n"
                     "# general\n[general]\nscroll_step = 3\nfuture_key = 1\n\n# tail\n");
    /* Replace in place: only that line changes. */
    assert(config_set(path, "general", "scroll_step", "9"));
    /* New key in an existing section goes after its last key, before blank/comment tail. */
    assert(config_set(path, "general", "tray", "false"));
    assert(config_set(path, "keybindings", "open", "\"ctrl+shift+g\""));
    /* Unknown section is appended. */
    assert(config_set(path, "extra", "k", "2"));
    assert_text(path, "# top comment\n[keybindings]\nopen = \"ctrl+shift+g\" # chord\n\n"
                      "# general\n[general]\nscroll_step = 9\nfuture_key = 1\ntray = false\n\n# tail\n"
                      "\n[extra]\nk = 2\n");
    assert(!exists(tmp));
    reset();
    assert(config_load(&g_cfg, path));
    assert(g_cfg.scroll_step == 9 && !g_cfg.tray && g_cfg.notify);
    assert(strcmp(g_cfg.kb_open, "ctrl+shift+g") == 0);

    /* Values that cannot be one line are refused and leave the file alone. */
    assert(!config_set(path, "general", "scroll_step", "1\n[x]"));
    assert(g_cfg.scroll_step == 9);

    /* Excluded apps round-trip through config_quote, escapes included. */
    char a[64], b[64], list[160];
    assert(config_quote("Code \"Insiders\"", a, sizeof a) && config_quote("C:\\Apps\\x.exe", b, sizeof b));
    snprintf(list, sizeof list, "[%s, %s]", a, b);
    assert(config_set(path, "general", "excluded_apps", list));
    reset();
    assert(config_load(&g_cfg, path));
    assert(g_cfg.excluded_count == 2);
    assert(strcmp(g_cfg.excluded_apps[0], "Code \"Insiders\"") == 0);
    assert(strcmp(g_cfg.excluded_apps[1], "C:\\Apps\\x.exe") == 0);
    remove(path);

    /* An array over several lines loads whole and is replaced whole. */
    write_text(path, "[general]\nexcluded_apps = [ # why\n  \"KeePassXC\", # ]\n\n  \"C#] App\",\n]\ntray = false\n");
    reset();
    assert(config_load(&g_cfg, path) && g_cfg.excluded_count == 2 && !g_cfg.tray);
    assert(config_is_excluded_app(&g_cfg, "KeePassXC") && config_is_excluded_app(&g_cfg, "C#] App"));
    assert(config_set(path, "general", "excluded_apps", "[\"a\"]"));
    assert_text(path, "[general]\nexcluded_apps = [\"a\"]\ntray = false\n");
    /* The note after a value stays; a # inside quotes is no note. */
    write_text(path, "[general]\r\nexcluded_apps = [\"C#\"]\t# why \"x\"\r\ntray = true#on");
    assert(config_set(path, "general", "excluded_apps", "[\"b\"]") && config_set(path, "general", "tray", "false"));
    assert_text(path, "[general]\r\nexcluded_apps = [\"b\"] # why \"x\"\r\ntray = false #on\r\n");
    write_text(path, "[general]\nexcluded_apps = \"one\"\n");
    reset();
    assert(config_load(&g_cfg, path) && g_cfg.excluded_count == 1);
    /* A list that would lose names is an error, not a shorter list. */
    static const char *const broken[] = {
        "[\"a\",\n\"b\"\n", "[\"a\", b]\n", "[\"a]\n", "a\n",
        "[\"1\",\"2\",\"3\",\"4\",\"5\",\"6\",\"7\",\"8\",\"9\"]\n",
    };
    for (size_t i = 0; i < sizeof broken / sizeof *broken; i++) {
        char text[128];
        snprintf(text, sizeof text, "[general]\nexcluded_apps = %s", broken[i]);
        write_text(path, text);
        reset();
        assert(!config_load(&g_cfg, path));
    }
    remove(path);
#ifndef _WIN32
    /* A symlinked config stays a symlink; its target gets the change. */
    char target[300];
    snprintf(target, sizeof target, "%s/target.toml", dir);
    write_text(target, "[general]\ntray = true\n");
    assert(symlink("target.toml", path) == 0);
    assert(config_set(path, "general", "tray", "false"));
    struct stat link;
    assert(lstat(path, &link) == 0 && S_ISLNK(link.st_mode));
    assert_text(target, "[general]\ntray = false\n");
    remove(path);
    /* Permissions survive the rewrite, stricter or looser than the umask. */
    static const mode_t modes[] = { 0600, 0664 };
    for (size_t i = 0; i < sizeof modes / sizeof *modes; i++) {
        assert(chmod(target, modes[i]) == 0 && config_set(target, "general", "tray", "true"));
        assert(stat(target, &link) == 0 && (link.st_mode & 0777) == modes[i]);
    }
    remove(target);
#endif

    /* A NUL (UTF-16, a damaged disk) would end the copy there: leave the file alone. */
    static const char nul[] = "[general]\n# \0\nexcluded_apps = [\"a\"]\n";
    char kept[sizeof nul];
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(nul, 1, sizeof nul - 1, f) == sizeof nul - 1 && fclose(f) == 0);
    assert(!config_set(path, "general", "tray", "false"));
    reset();
    assert(!config_load(&g_cfg, path));
#ifndef _WIN32
    assert(!config_load(&g_cfg, dir)); /* opens, but cannot be read */
#endif
    /* Excluded apps may be missing now: no grid until a good file loads. */
    panel_open();
    assert(!panel_visible() && notifies == 1);
    f = fopen(path, "rb");
    assert(f && fread(kept, 1, sizeof kept, f) == sizeof nul - 1 && fclose(f) == 0);
    assert(memcmp(kept, nul, sizeof nul - 1) == 0);
    remove(path);

    /* Missing file and directories are created; strict bools. */
    snprintf(sub, sizeof sub, "%s/a/b/curuk.toml", dir);
    assert(config_set(sub, "general", "notify", "false"));
    assert_text(sub, "[general]\nnotify = false\n");
    /* UTF-8 BOM (Notepad, PowerShell 5.1): first line still parses, BOM kept on write. */
    write_text(sub, "\xEF\xBB\xBF[general]\r\ntray = false\r\n");
    reset();
    assert(config_load(&g_cfg, sub) && !g_cfg.tray);
    assert(config_set(sub, "general", "tray", "true"));
    assert_text(sub, "\xEF\xBB\xBF[general]\r\ntray = true\r\n");
    /* CRLF file: inserted lines and new sections use CRLF too. */
    assert(config_set(sub, "general", "notify", "false"));
    assert(config_set(sub, "keybindings", "open", "\"\""));
    assert_text(sub, "\xEF\xBB\xBF[general]\r\ntray = true\r\nnotify = false\r\n\r\n[keybindings]\r\nopen = \"\"\r\n");
    write_text(sub, "[general]\nnotify = yes\ntray = 1\n");
    reset();
    assert(config_load(&g_cfg, sub));
    assert(g_cfg.notify && g_cfg.tray);
    remove(sub);
    snprintf(sub, sizeof sub, "%s/a/b", dir);
    assert(rmdir(sub) == 0);
    snprintf(sub, sizeof sub, "%s/a", dir);
    assert(rmdir(sub) == 0);
    assert(rmdir(dir) == 0);
}

static void
test_reload(void)
{
    char dir[512], path[600];
    temp_dir(dir, sizeof dir);
    snprintf(path, sizeof path, "%s/curuk.toml", dir);
    reset();
    rebinds = notifies = tray_shows = 0;
    rebind_ok = true;
    tray_state = true;
    snprintf(bound, sizeof bound, "%s", g_cfg.kb_open);
    g_config_path = path;

    /* No file: defaults, nothing to rebind. */
    assert(curuk_reload() && rebinds == 0 && notifies == 0);

    write_text(path, "[keybindings]\nopen = \"ctrl+alt+g\"\n[general]\nscroll_step = 5\ntray = false\n");
    assert(ipc_dispatch_command("reload"));
    assert(strcmp(bound, "ctrl+alt+g") == 0 && strcmp(g_cfg.kb_open, "ctrl+alt+g") == 0);
    assert(g_cfg.scroll_step == 5 && tray_shows == 1 && !tray_state && notifies == 0);

    /* Taken hotkey: old one stays bound, the rest applies, user is told. */
    rebind_ok = false;
    write_text(path, "[keybindings]\nopen = \"ctrl+alt+x\"\n[general]\nscroll_step = 6\ntray = false\n");
    assert(curuk_reload());
    assert(strcmp(bound, "ctrl+alt+g") == 0 && strcmp(g_cfg.kb_open, "ctrl+alt+g") == 0);
    assert(g_cfg.scroll_step == 6 && notifies == 1 && strstr(last_notify, "ctrl+alt+x"));

    /* notify = false keeps it in the log only. */
    write_text(path, "[keybindings]\nopen = \"ctrl+alt+y\"\n[general]\nnotify = false\n");
    assert(curuk_reload() && notifies == 1 && !g_cfg.notify);
    assert(tray_shows == 2 && tray_state);

    /* Broken file: nothing changes. */
    write_text(path, "[general\nscroll_step = 7\n");
    int before = g_cfg.scroll_step;
    assert(!curuk_reload() && g_cfg.scroll_step == before);
#ifndef _WIN32
    /* Unreadable is not missing: excluded_apps must survive. A symlink to itself
       cannot be opened, not even by root. */
    remove(path);
    assert(symlink("curuk.toml", path) == 0);
    assert(!curuk_reload() && g_cfg.scroll_step == before);
#endif

    /* --no-tray wins over the config. */
    g_no_tray = true;
    assert(!curuk_tray_wanted());
    g_no_tray = false;

    g_config_path = NULL;
    rebind_ok = true;
    remove(path);
    assert(rmdir(dir) == 0);
}

static bool
hotkey_ok(const char *keys)
{
    return strncmp(keys, "ctrl+", 5) == 0 || strncmp(keys, "alt+", 4) == 0;
}

static void
test_settings_save(void)
{
    char dir[512], path[600];
    temp_dir(dir, sizeof dir);
    snprintf(path, sizeof path, "%s/curuk.toml", dir);
    reset();
    Config was = g_cfg;
    SettingsForm f = { .hotkey = "alt+;", .scroll_step = "3", .apps = "", .tray = true, .notify = true };

    /* Nothing changed: nothing written, nothing created. */
    assert(settings_save(path, &was, &f, hotkey_ok) == SETTINGS_SAVED && !exists(path));

    f.hotkey = "nope";
    assert(settings_save(path, &was, &f, hotkey_ok) == SETTINGS_BAD_HOTKEY);
    f.hotkey = "ctrl+alt+0123456789012345678901234567";
    assert(settings_save(path, &was, &f, hotkey_ok) == SETTINGS_BAD_HOTKEY);
    f.hotkey = "  ";
    const char *bad_steps[] = { "0", "65", "3x", "", "-1", "99999999999999999999" };
    for (size_t i = 0; i < sizeof bad_steps / sizeof *bad_steps; i++) {
        f.scroll_step = bad_steps[i];
        assert(settings_save(path, &was, &f, hotkey_ok) == SETTINGS_BAD_STEP);
    }
    f.scroll_step = " 7 ";
    f.apps = "a\nb\nc\nd\ne\nf\ng\nh\ni";
    assert(settings_save(path, &was, &f, hotkey_ok) == SETTINGS_BAD_APPS);
    f.apps = "bell\a";
    assert(settings_save(path, &was, &f, hotkey_ok) == SETTINGS_BAD_APPS);
    char longname[200];
    memset(longname, 'x', sizeof longname - 1);
    longname[sizeof longname - 1] = '\0';
    f.apps = longname;
    assert(settings_save(path, &was, &f, hotkey_ok) == SETTINGS_BAD_APPS);
    assert(!exists(path));

    /* Valid form: blank hotkey turns it off, CRLF and blank lines are fine,
       untouched keys keep their lines and comments. */
    write_text(path, "[general]\nscroll_step = 3 # mine\nnotify = true # keep\n");
    f.apps = "  Code \"Insiders\"  \r\n\r\nC:\\x.exe\n";
    f.tray = false;
    assert(settings_save(path, &was, &f, hotkey_ok) == SETTINGS_SAVED);
    assert_text(path, "[general]\nscroll_step = 7 # mine\nnotify = true # keep\n"
                      "excluded_apps = [\"Code \\\"Insiders\\\"\", \"C:\\\\x.exe\"]\ntray = false\n"
                      "\n[keybindings]\nopen = \"\"\n");
    Config now;
    config_defaults(&now);
    assert(config_load(&now, path));
    assert(!now.kb_open[0] && now.scroll_step == 7 && !now.tray && now.notify);
    char text[400];
    settings_apps_text(&now, text, sizeof text);
    assert(strcmp(text, "Code \"Insiders\"\nC:\\x.exe") == 0);

#ifndef _WIN32
    /* End to end: a running daemon gets "reload" and applies the file. */
    char runtime[] = "/tmp/curuk-core-ipc-XXXXXX";
    assert(mkdtemp(runtime) != NULL);
    assert(setenv("XDG_RUNTIME_DIR", runtime, 1) == 0);
    reset();
    rebind_ok = true;
    g_config_path = path;
    assert(ipc_server_start());
    f.hotkey = "ctrl+alt+k";
    assert(settings_save(path, &now, &f, hotkey_ok) == SETTINGS_APPLIED);
    for (int i = 0; i < 3 && strcmp(g_cfg.kb_open, "ctrl+alt+k") != 0; i++)
        ipc_dispatch();
    assert(strcmp(g_cfg.kb_open, "ctrl+alt+k") == 0 && g_cfg.scroll_step == 7 && !g_cfg.tray);
    ipc_server_stop();
    g_config_path = NULL;
    assert(rmdir(runtime) == 0);
#endif
    remove(path);
    assert(rmdir(dir) == 0);
}

static void
test_hotkey_parse(void)
{
    static const struct { const char *text; unsigned mods; int key; } good[] = {
        { "alt+;", HOTKEY_ALT, ';' }, { "Ctrl+Shift+G", HOTKEY_CTRL | HOTKEY_SHIFT, 'g' },
        { "cmd+win+Enter", HOTKEY_SUPER, '\r' }, { "option+f12", HOTKEY_ALT, HOTKEY_F1 + 11 },
        { "f1", 0, HOTKEY_F1 }, { "f", 0, 'f' }, { "ctrl+up", HOTKEY_CTRL, 0x81 },
        { "super+F13", HOTKEY_SUPER, 0 }, { "Print", 0, 0 },
    };
    static const char *const bad[] = {
        "", "+", "alt+", "+g", "alt++", "hyper+g", "altgr+;", "ctl+g", "alt +;", "alt-;+g",
        "ctrl+alt+shift+super+win+backspace",
    };
    Hotkey hk;
    for (size_t i = 0; i < sizeof good / sizeof *good; i++)
        assert(hotkey_parse(good[i].text, &hk) && hk.mods == good[i].mods && hk.key == good[i].key);
    assert(hotkey_parse("super+F13", &hk) && strcmp(hk.name, "F13") == 0);
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        assert(!hotkey_parse(bad[i], &hk));
    assert(!hotkey_parse(NULL, &hk));
}

static void
test_ipc_parse(void)
{
    IpcCmd cmd = {0};
    assert(ipc_parse_command("panel", &cmd) && cmd.type == IPC_CMD_PANEL);
    assert(ipc_parse_command("grid", &cmd) && cmd.type == IPC_CMD_PANEL);
    assert(ipc_parse_command(" Reload ", &cmd) && cmd.type == IPC_CMD_RELOAD);
    assert(!ipc_parse_command("activate_grid", &cmd));
    assert(ipc_parse_command("scroll 1 -3", &cmd) && cmd.type == IPC_CMD_SCROLL);
    assert(cmd.a == 1 && cmd.b == -3);
}

#ifndef _WIN32
/* The command can arrive after the connection was accepted; it must not wait
   for the next client, and a client that says nothing must not hold the grid. */
/* A burst while the daemon is busy waits its turn instead of failing. */
static void
test_ipc_burst(void)
{
    char runtime[] = "/tmp/curuk-core-ipc-XXXXXX";
    assert(mkdtemp(runtime) != NULL);
    assert(setenv("XDG_RUNTIME_DIR", runtime, 1) == 0);
    assert(ipc_server_start());
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", ipc_endpoint());
    int fds[40];
    for (int i = 0; i < 40; i++) {
        fds[i] = socket(AF_UNIX, SOCK_STREAM, 0);
        assert(fds[i] >= 0 && fcntl(fds[i], F_SETFL, O_NONBLOCK) == 0);
        assert(connect(fds[i], (struct sockaddr *)&addr, sizeof addr) == 0);
    }
    for (int i = 0; i < 40; i++) close(fds[i]);
    ipc_server_stop();
    assert(rmdir(runtime) == 0);
}

static void
test_ipc_late_command(void)
{
    char runtime[] = "/tmp/curuk-core-ipc-XXXXXX";
    assert(mkdtemp(runtime) != NULL);
    assert(setenv("XDG_RUNTIME_DIR", runtime, 1) == 0);
    reset();
    assert(ipc_server_start());
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", ipc_endpoint());
    int silent = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(silent >= 0 && connect(silent, (struct sockaddr *)&addr, sizeof addr) == 0);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) _exit(1);
        nanosleep(&(struct timespec){ 0, 300000000 }, NULL); /* past the silent client */
        _exit(write(fd, "panel\n", 6) == 6 ? 0 : 1);
    }
    nanosleep(&(struct timespec){ 0, 100000000 }, NULL);
    ipc_dispatch(); /* the silent client: gives up */
    ipc_dispatch(); /* accepted before its command was written */
    assert(panel_visible());
    int status = 1;
    assert(waitpid(child, &status, 0) == child && status == 0);
    panel_close();
    close(silent);
    ipc_server_stop();
    assert(rmdir(runtime) == 0);
}

/* The read limit covers the whole client, not each byte. */
static void
test_ipc_slow_client(void)
{
    assert(ipc_server_start());
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", ipc_endpoint());
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) _exit(1);
        for (int i = 0; i < 40 && write(fd, "x", 1) == 1; i++)
            nanosleep(&(struct timespec){ 0, 50000000 }, NULL);
        _exit(0);
    }
    struct pollfd ready = { .fd = ipc_server_fd(), .events = POLLIN };
    assert(poll(&ready, 1, 5000) == 1);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    ipc_dispatch();
    clock_gettime(CLOCK_MONOTONIC, &t1);
    assert((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000 < 1000);
    assert(waitpid(child, NULL, 0) == child);
    ipc_server_stop();
}

#ifndef __APPLE__
/* Without XDG_RUNTIME_DIR the socket sits in a private directory, or nowhere. */
static void
test_ipc_private_dir(void)
{
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        unsetenv("XDG_RUNTIME_DIR");
        char dir[64];
        struct stat st;
        snprintf(dir, sizeof dir, "/tmp/curuk-%u", (unsigned)getuid());
        bool made = mkdir(dir, 0755) == 0 && chmod(dir, 0755) == 0;
        assert(!made || !ipc_endpoint()[0]); /* open to others: refused */
        if (made) assert(rmdir(dir) == 0);
        const char *path = ipc_endpoint();
        assert(strncmp(path, dir, strlen(dir)) == 0 && strcmp(path + strlen(dir), "/curuk.sock") == 0);
        assert(stat(dir, &st) == 0 && (st.st_mode & 0777) == 0700);
        if (made) assert(rmdir(dir) == 0);
        _exit(0);
    }
    int status = 1;
    assert(waitpid(child, &status, 0) == child && status == 0);
}
#endif

/* A server that never started owns nothing at its path. */
static void
test_ipc_stop_keeps_foreign_file(void)
{
    int fd = open(ipc_endpoint(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(fd >= 0 && close(fd) == 0);
    assert(!ipc_server_start());
    ipc_server_stop();
    assert(access(ipc_endpoint(), F_OK) == 0);
    assert(unlink(ipc_endpoint()) == 0);
}

/* Daemons started together over a stale socket: exactly one wins. */
static void
test_ipc_start_race(void)
{
    enum { N = 8 };
    for (int round = 0; round < 50; round++) {
        struct sockaddr_un addr = { .sun_family = AF_UNIX };
        snprintf(addr.sun_path, sizeof addr.sun_path, "%s", ipc_endpoint());
        int stale = socket(AF_UNIX, SOCK_STREAM, 0);
        assert(stale >= 0 && bind(stale, (struct sockaddr *)&addr, sizeof addr) == 0);
        close(stale);
        int go[2], result[2], hold[2];
        assert(pipe(go) == 0 && pipe(result) == 0 && pipe(hold) == 0);
        for (int i = 0; i < N; i++) {
            pid_t child = fork();
            assert(child >= 0);
            if (!child) {
                char c;
                close(go[1]);
                close(hold[1]);
                if (read(go[0], &c, 1) != 0) _exit(1);
                c = ipc_server_start() ? 1 : 0;
                if (write(result[1], &c, 1) != 1) _exit(1);
                if (read(hold[0], &c, 1) != 0) _exit(1); /* until all have tried */
                _exit(0);
            }
        }
        close(go[0]);
        close(go[1]);
        int won = 0;
        for (int i = 0; i < N; i++) {
            char c;
            assert(read(result[0], &c, 1) == 1);
            won += c;
        }
        close(hold[0]);
        close(hold[1]);
        close(result[0]);
        close(result[1]);
        for (int i = 0; i < N; i++) assert(wait(NULL) > 0);
        assert(won == 1);
        assert(unlink(ipc_endpoint()) == 0);
    }
}
#endif

static void
test_ipc_liveness(void)
{
#ifndef _WIN32
    char runtime[] = "/tmp/curuk-core-ipc-XXXXXX";
    assert(mkdtemp(runtime) != NULL);
    assert(setenv("XDG_RUNTIME_DIR", runtime, 1) == 0);
#endif
    reset();
#ifndef _WIN32
    /* Owner-only even under a permissive umask: no window before a chmod. */
    mode_t old_mask = umask(0);
    assert(ipc_server_start());
    umask(old_mask);
    struct stat st;
    assert(stat(ipc_endpoint(), &st) == 0 && (st.st_mode & 0777) == 0600);
    /* Second daemon must not steal a live endpoint. */
    assert(ipc_peer_alive() && !ipc_server_start());
#else
    assert(ipc_server_start());
#endif
    assert(ipc_send_command("panel"));
#ifndef _WIN32
    int fd = ipc_server_fd();
    assert(fd >= 0);
    ipc_dispatch();
    ipc_dispatch();
    assert(fd == ipc_server_fd());
#else
    /* SendMessageTimeout dispatches WM_COPYDATA synchronously: one open, no second toggle. */
#endif
    assert(panel_visible() && g_mode == MODE_PANEL);
    assert(grabs == 1 && shows == 1);
    panel_close();
    assert(!panel_visible() && releases == 1 && hides == 1);
    ipc_server_stop();
#ifndef _WIN32
    assert(rmdir(runtime) == 0);
#endif
}

/* Mixed sizes, one left of the origin, a gap below the small one. */
static void
test_nearest_screen(void)
{
    static const Rect all[] = {
        { 0, 0, 2560, 1440 }, { 2560, 360, 1920, 1080 }, { -1080, -200, 1080, 1920 },
    };
    static const struct { double x, y; int want; } at[] = {
        { 0, 0, 0 }, { 2559.9, 700, 0 }, { 2560, 700, 1 }, { -0.5, 100, 2 }, { -1080, -200, 2 },
        { 3000, 0, 1 }, { 1200, 2000, 0 }, { 9999, 9999, 1 },
    };
    for (size_t i = 0; i < sizeof at / sizeof *at; i++) {
        Rect got = nearest_screen(all, 3, (Point){ at[i].x, at[i].y });
        assert(got.x == all[at[i].want].x && got.w == all[at[i].want].w);
    }
}

static void
test_labels(void)
{
    assert(strlen(KEYS) == PANEL_REGIONS && PANEL_REGIONS == 20);
    assert(strcmp(KEYS, WANT_KEYS) == 0);
    for (int i = 0; i < PANEL_REGIONS; i++) {
        assert(KEYS[i] >= 'a' && KEYS[i] <= 'z');
        assert(KEYS[i] != 'h' && KEYS[i] != 'j' && KEYS[i] != 'k' && KEYS[i] != 'l');
        assert(KEYS[i] != 'm' && KEYS[i] != 'y' && KEYS[i] != DRAG_KEY);
        for (int j = i + 1; j < PANEL_REGIONS; j++)
            assert(KEYS[i] != KEYS[j]);
    }
}

static void
test_two_step_and_case(void)
{
    reset();
    panel_open();
    assert(panel_visible() && g_mode == MODE_PANEL);
    CurukBox root = panel_region();
    assert(root.x == 100 && root.y == 100 && root.w == 400 && root.h == 300);
    /* 'a' is index 5: row 1, col 0 of 400x300 -> [100,180) x [175,250). */
    panel_key('a');
    CurukBox r = panel_region();
    assert(r.x == 100 && r.y == 175 && r.w == 80 && r.h == 75);
    /* 'e' is index 2: row 0, col 2 of 80x75 -> x = 100 + 32 = 132, w = 16. */
    panel_key('e');
    r = panel_region();
    assert(r.x == 100 + 32 && r.y == 175 && r.w == 16 && r.h == 18);
    assert(r.x + r.w == 148);
    /* Case-insensitive: 'Q' (upper) selects the same as 'q' (lower). */
    panel_open();
    panel_open();
    panel_key('a');
    panel_key('e');
    panel_key('Q');
    CurukBox upper = panel_region();
    panel_open();
    panel_open();
    panel_key('a');
    panel_key('e');
    panel_key('q');
    CurukBox lower = panel_region();
    assert(upper.x == lower.x && upper.y == lower.y && upper.w == lower.w && upper.h == lower.h);
    assert(panel_visible());
    assert_mouse_untouched();
}

static void
test_partition(void)
{
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < PANEL_REGIONS; i++) {
            reset();
            panel_open();
            for (int k = 0; k < pass; k++)
                panel_key('a');
            CurukBox p = panel_region();
            panel_key(KEYS[i]);
            CurukBox r = panel_region();
            assert(r.w >= 1 && r.h >= 1);
            assert(r.x >= p.x && r.y >= p.y &&
                   r.x + r.w <= p.x + p.w && r.y + r.h <= p.y + p.h);
            if (i % PANEL_COLS == 0)
                assert(r.x == p.x && r.w == (int)((long long)p.w * 1 / PANEL_COLS));
            if (i < PANEL_COLS)
                assert(r.y == p.y);
        }
    }
    reset();
    panel_open();
    panel_key(KEYS[19]); /* last region touches the bottom-right corner */
    CurukBox r = panel_region();
    assert(r.x + r.w == 500 && r.y + r.h == 400);
}

static void
test_enter_any_depth_and_clicks_current_aim(void)
{
    reset();
    panel_open();
    /* Enter before any letter does nothing. */
    panel_key('\r');
    assert(panel_visible() && clicks == 0 && moves == 0);
    /* One letter: Enter clicks the region centre at once. */
    panel_key('t'); /* row 0, col 4 -> [420,500) x [100,175) */
    CurukBox r = panel_region();
    assert(r.x == 420 && r.y == 100 && r.w == 80 && r.h == 75);
    assert(moves == 0);
    panel_key('\r');
    assert(clicks == 1 && last_btn == MOUSE_LEFT);
    assert(last_click_x == r.x + r.w / 2 && last_click_y == r.y + r.h / 2);
    assert(last_move_x == last_click_x && last_move_y == last_click_y);
    assert(moves == 0);
    assert(!panel_visible() && g_mode == MODE_IDLE && releases == 1 && hides == 1);

    /* Arrows move the aim and Enter clicks the nudged point. */
    reset();
    panel_open();
    panel_key('t'); /* [420,500) x [100,175), centre 460,137 */
    panel_key(0x83);
    panel_key(0x81);
    panel_key('\r');
    assert(clicks == 1);
    assert(last_click_x == 459 && last_click_y == 136);
    assert(!panel_visible());
}

static void
test_secondary_and_double_click(void)
{
    /* No letter yet: m/y do nothing, grid stays open. */
    reset();
    panel_open();
    panel_key('m');
    panel_key('y');
    assert(panel_visible() && clicks == 0 && dclicks == 0 && moves == 0);
    /* m = secondary click at the same aim as Enter, grid closes. */
    panel_key('t'); /* centre 460,137 */
    panel_key('M');
    assert(clicks == 1 && last_btn == MOUSE_RIGHT && dclicks == 0);
    assert(last_click_x == 460 && last_click_y == 137 && moves == 0);
    assert(!panel_visible() && g_mode == MODE_IDLE && releases == 1 && hides == 1);
    /* y = double-click at the nudged aim, single click counter untouched. */
    reset();
    panel_open();
    panel_key('t');
    panel_key(0x83);
    panel_key(0x81);
    panel_key('Y');
    assert(dclicks == 1 && clicks == 0 && last_btn == MOUSE_LEFT);
    assert(last_dclick_x == 459 && last_dclick_y == 136 && moves == 2);
    assert(!panel_visible() && g_mode == MODE_IDLE && releases == 1 && hides == 1);
    /* Both share Enter's scope guard: scope loss closes with nothing sent. */
    reset();
    panel_open();
    panel_key('a');
    scope_state.identity = 9;
    panel_key('m');
    assert(clicks == 0 && dclicks == 0 && moves == 0 && !panel_visible());
    reset();
    panel_open();
    panel_key('a');
    scope_state.w = 500;
    panel_key('y');
    assert(clicks == 0 && dclicks == 0 && moves == 0 && !panel_visible());
    /* Not frontmost: m/y ignored. */
    reset();
    panel_open();
    panel_key('a');
    frontmost = false;
    panel_key('m');
    panel_key('y');
    assert(clicks == 0 && dclicks == 0 && moves == 0 && panel_visible());
    /* Missing backend op: closes without moving or clicking. */
    reset();
    struct platform_ops no_dclick = test_ops;
    no_dclick.mouse_dclick = NULL;
    g_ops = &no_dclick;
    panel_open();
    panel_key('a');
    panel_key('y');
    assert(clicks == 0 && dclicks == 0 && moves == 0 && !panel_visible());
    reset();
    struct platform_ops no_click = test_ops;
    no_click.mouse_click = NULL;
    g_ops = &no_click;
    panel_open();
    panel_key('a');
    panel_key('m');
    assert(clicks == 0 && dclicks == 0 && moves == 0 && !panel_visible());
}

/* Backends clear and damage only panel_extent(), so it must cover every mark
   panel_draw paints: the region border, the aim cross and the drag anchors. */
static void
test_extent_covers_drawing(void)
{
    char drag[2] = { DRAG_KEY, 0 };
    reset();
    Rect e = panel_extent();
    assert(e.w <= 0 || e.h <= 0); /* hidden: nothing drawn */
    panel_open(); /* region [100,500) x [100,400) */
    e = panel_extent();
    assert(rect_holds(e, 100 - 2, 100 - 2, 400 + 4, 300 + 4));
    assert(rect_holds(e, 300 - 16, 250 - 16, 33, 33));
    panel_key('t'); /* [420,500) x [100,175), aim 460,137 */
    Rect t = panel_extent();
    assert(rect_holds(t, 420 - 2, 100 - 2, 80 + 4, 75 + 4));
    assert(t.w < e.w && t.h < e.h); /* a zoomed grid damages less */
    press(drag); /* anchor at 460,137, grid back to the full region */
    panel_key('q'); /* aim 140,137 */
    Rect d = panel_extent();
    assert(rect_holds(d, 460 - 16, 137 - 16, 33, 33)); /* anchor ring */
    assert(rect_holds(d, 140 - 16, 137 - 16, 33, 33));
    panel_key(0x1b);
    assert(panel_extent().w <= 0);
    /* At 2x a label box (35x30) is wider than a zoomed cell (16x18): it
       overhangs the region, and the extent must still cover it. */
    platform_draw_set_scale(2.0);
    reset();
    panel_open();
    panel_key('t'); /* [420,500) x [100,175): cells 16 x 18.75 */
    double tw = 18 * 0.61 + 24, th = 18 + 12;
    Rect z = panel_extent();
    assert(rect_holds(z, 420 + (16 - tw) / 2.0, 100 + (18 - th) / 2.0, tw, th));
    assert(rect_holds(z, 484 + (16 - tw) / 2.0, 156 + (19 - th) / 2.0, tw, th));
    platform_draw_set_scale(1.0);
}

static void
test_drag(void)
{
    char drag[2] = { DRAG_KEY, 0 };
    /* The drag key is not a label, movement key or click key. */
    assert(!strchr(KEYS, DRAG_KEY) && DRAG_KEY != 'h' && DRAG_KEY != 'j' &&
           DRAG_KEY != 'k' && DRAG_KEY != 'l' && DRAG_KEY != 'm' && DRAG_KEY != 'y');
    /* With no letter chosen the drag anchor is a no-op. */
    reset();
    panel_open();
    press(drag);
    press(drag);
    press(drag);
    assert(panel_visible() && drags == 0 && clicks == 0 && moves == 0 && scrolls == 0);
    panel_key('t'); /* [420,500) x [100,175), aim 460,137 */
    /* Tab anchors the start and resets the grid to the initial region. */
    press(drag);
    CurukBox root = panel_region();
    assert(root.x == 100 && root.y == 100 && root.w == 400 && root.h == 300);
    panel_key(0x83);
    panel_key(0x81); /* 299,249: back from the whole grid's centre */
    assert(panel_visible() && drags == 0 && clicks == 0 && moves == 2 && scrolls == 0);
    /* A fresh region selection (not the anchor) picks the drop point. */
    panel_key('q'); /* [100,180) x [100,175), aim 140,137 */
    panel_key(0x84); /* 141,137 */
    panel_key(0x82); /* 141,138 */
    assert(panel_visible() && drags == 0 && clicks == 0 && moves == 4 && scrolls == 0);
    assert(pointer_state.x == 141 && pointer_state.y == 138);
    /* Enter confirms: one scoped press at the anchor, move, release at drop. */
    panel_key('\r');
    assert(drags == 1 && clicks == 0 && scrolls == 0 && dclicks == 0);
    assert(last_drag_x0 == 460 && last_drag_y0 == 137);
    assert(last_drag_x1 == 141 && last_drag_y1 == 138);
    assert(!panel_visible() && g_mode == MODE_IDLE && releases == 1 && hides == 1);

    /* A second region key still selects a drop on the reset grid. */
    reset();
    panel_open();
    panel_key('t');
    press(drag);
    panel_key('q');
    panel_key('\r');
    assert(drags == 1 && !panel_visible());
    assert(last_drag_x0 == 460 && last_drag_y0 == 137);
    assert(last_drag_x1 == 140 && last_drag_y1 == 137);

    /* While anchored no click, scroll, menu, double-click or Backspace runs;
       moving does. */
    reset();
    panel_open();
    panel_key('t');
    press(drag);
    press("jmlyhkl\x85\x86");
    panel_key(127);
    assert(panel_visible() && drags == 0 && clicks == 0 && dclicks == 0 &&
           moves == 5 && scrolls == 0);
    panel_key('\r');
    assert(drags == 1 && last_drag_x1 == 301 && last_drag_y1 == 250 && !panel_visible());

    /* Escape cancels the drag with no button effects. */
    reset();
    panel_open();
    panel_key('t');
    panel_key('a');
    press(drag);
    panel_key('q');
    panel_key(0x84);
    panel_key(27);
    assert(!panel_visible() && drags == 0 && clicks == 0 && moves == 1 && scrolls == 0);

    /* Negative coordinates are valid anchors and drops. The grid starts on the
       screen; Tab reacquires the negative window as the drop region. */
    reset();
    screen_state = (Rect){ -600, -500, 800, 600 };
    pointer_state = (Point){ 900, 900 };
    scope_state.x = -500;
    scope_state.y = -400;
    scope_state.w = 400;
    scope_state.h = 300;
    panel_open();
    assert(panel_region().x == -500 && panel_region().y == -400);
    panel_key('t'); /* [-500,-420) x [-400,-325), aim -460,-363 */
    press(drag);
    assert(panel_region().x == -500 && panel_region().y == -400);
    panel_key('q'); /* [-500,-420) x [-400,-325), aim -460,-363 */
    panel_key(0x83);
    panel_key(0x82);
    panel_key('\r');
    assert(drags == 1 && !panel_visible());
    assert(last_drag_x0 == -140 && last_drag_y0 == -363);
    assert(last_drag_x1 == -461 && last_drag_y1 == -362);

    /* Scope loss between anchor and confirm closes without any mouse effect. */
    reset();
    panel_open();
    panel_key('t');
    press(drag);
    scope_state.identity = 9;
    panel_key('\r');
    assert(drags == 0 && clicks == 0 && moves == 0 && scrolls == 0 && !panel_visible());
    reset();
    panel_open();
    panel_key('t');
    press(drag);
    scope_present = false;
    panel_key('\r');
    assert(drags == 0 && clicks == 0 && moves == 0 && !panel_visible());
    reset();
    panel_open();
    panel_key('t');
    press(drag);
    scope_state.w = 500;
    panel_key('\r');
    assert(drags == 0 && clicks == 0 && moves == 0 && !panel_visible());

    /* Not frontmost: anchor, drop and confirm are all ignored. */
    reset();
    panel_open();
    panel_key('t');
    frontmost = false;
    press(drag);
    panel_key('q');
    panel_key('\r');
    assert(drags == 0 && clicks == 0 && moves == 0 && panel_visible());
    frontmost = true;

    /* Unsupported capability: Tab leaves the grid alone, no events. */
    reset();
    struct platform_ops no_drag = test_ops;
    no_drag.mouse_drag = NULL;
    g_ops = &no_drag;
    panel_open();
    panel_key('t');
    CurukBox before = panel_region();
    int draws_before = draws;
    press(drag);
    assert(panel_visible() && draws == draws_before);
    assert(panel_region().x == before.x && panel_region().y == before.y &&
           panel_region().w == before.w && panel_region().h == before.h);
    panel_key('q');
    panel_key('\r');
    assert(drags == 0 && clicks == 1 && moves == 0 && scrolls == 0 && !panel_visible());

    /* The drag callback owns start, move and release: mouse_move is not needed. */
    reset();
    no_drag = test_ops;
    no_drag.mouse_move = NULL;
    g_ops = &no_drag;
    panel_open();
    panel_key('t');
    press(drag);
    panel_key('\r');
    assert(drags == 1 && clicks == 0 && moves == 0 && !panel_visible());
    assert(last_drag_x0 == 460 && last_drag_y0 == 137);
    assert(last_drag_x1 == 300 && last_drag_y1 == 250);

    /* Backend failure mid-way is reported through the return value; core
       closes the grid and does not retry. */
    reset();
    drag_ok = false;
    panel_open();
    panel_key('t');
    press(drag);
    panel_key('\r');
    assert(drags == 1 && drag_failures == 1 && clicks == 0 && !panel_visible());
}

static void
test_arrows_any_depth_and_clamp(void)
{
    reset();
    panel_open();
    panel_key('t');
    panel_key(0x84);
    panel_key(0x82);
    panel_key('\r');
    assert(clicks == 1 && last_click_x == 461 && last_click_y == 138);
    assert(moves == 2 && pointer_state.x == 461 && pointer_state.y == 138);

    /* A move places the aim, so a click needs no letter; h j k l match the arrows. */
    reset();
    panel_open();
    press("10h10Kj\r");
    assert(clicks == 1 && last_click_x == 290 && last_click_y == 241);

    /* Moves stop at the edge of the grid. */
    reset();
    panel_open();
    for (int i = 0; i < 9; i++)
        press("99h99k");
    assert(pointer_state.x == 100 && pointer_state.y == 100);
    for (int i = 0; i < 9; i++)
        press("99l99j");
    assert(pointer_state.x == 499 && pointer_state.y == 399);

    /* Leaving the chosen cell brings the whole grid back, aim kept. */
    reset();
    panel_open();
    press("t"); /* [420,500) x [100,175), centre 460,137 */
    press("40h");
    assert(panel_region().w == 80 && pointer_state.x == 420);
    press("h");
    assert(panel_region().w == 400 && pointer_state.x == 419);
    press("\r");
    assert(clicks == 1 && last_click_x == 419 && last_click_y == 137);

    /* A letter after a move works as before; Backspace asks for a target again. */
    reset();
    panel_open();
    press("hq");
    panel_key(127);
    panel_key('\r');
    assert(clicks == 0);
    panel_key('q');
    CurukBox r = panel_region();
    assert(r.x == 100 && r.y == 100 && r.w == 80 && r.h == 75);
    panel_key('\r');
    assert(last_click_x == 140 && last_click_y == 137);
    assert(clicks == 1);
}

static bool animating;
static void mock_animate(bool on) { animating = on; }

static void
run_ticks(double seconds, double dt)
{
    for (double t = 0; t < seconds; t += dt)
        panel_tick(dt);
}

/* Held movement keys on a backend that has frames and key releases. */
static void
test_glide(void)
{
    struct platform_ops ops = test_ops;
    ops.panel_animate = mock_animate;
    reset();
    g_ops = &ops;
    scope_state.x = scope_state.y = 0;
    scope_state.w = 800;
    scope_state.h = 600;
    pointer_state = (Point){ 10, 300 };

    /* A tap is one point however long the frame takes; key repeat adds none. */
    panel_open();
    panel_key('l');
    assert(animating && pointer_state.x == 11);
    panel_key('l');
    panel_tick(0.05);
    assert(pointer_state.x == 11);
    panel_key_up('l');
    assert(!animating);
    run_ticks(1, 0.01);
    assert(pointer_state.x == 11 && moves == 1);

    /* Held: starts slowly, speeds up, stops at the edge and on release. */
    panel_key('l');
    run_ticks(0.3, 0.01);
    double early = pointer_state.x - 12;
    assert(early > 0 && early < 20);
    run_ticks(0.3, 0.01);
    assert(pointer_state.x - 12 - early > 2 * early);
    run_ticks(2, 0.01);
    assert(pointer_state.x == 799 && pointer_state.y == 300);
    panel_key_up('l');
    int stopped = moves;
    run_ticks(1, 0.01);
    assert(moves == stopped && !animating);

    /* Two keys move diagonally; letting go of one keeps the other; h and Left
       are separate keys; opposite keys cancel out. */
    panel_key('h');
    panel_key('k');
    run_ticks(0.5, 0.01);
    double dx = 799 - pointer_state.x, dy = 300 - pointer_state.y;
    assert(dx > 5 && dx == dy);
    panel_key_up('k');
    double y = pointer_state.y;
    panel_key(KEY_LEFT);
    panel_key_up('h');
    double x = pointer_state.x;
    run_ticks(0.05, 0.01);
    assert(animating && pointer_state.x < x && pointer_state.y == y);
    panel_key('l');
    x = pointer_state.x;
    run_ticks(0.2, 0.01);
    assert(pointer_state.x == x);
    panel_key_up('l');
    panel_key_up(KEY_LEFT);
    assert(!animating);

    /* Shift turns a glide into a scroll; letting Shift go resumes moving. */
    panel_key('j');
    run_ticks(0.3, 0.01);
    y = pointer_state.y;
    panel_key('j' | KEY_SHIFT);
    run_ticks(0.3, 0.01);
    assert(!animating && scrolls == 1 && pointer_state.y == y);
    panel_key('j');
    assert(animating && pointer_state.y == y + 1);
    panel_key_up('j');

    /* A stall or a bad clock never makes it jump. */
    pointer_state.x = -1;
    panel_key('l');
    run_ticks(0.21, 0.01);
    x = pointer_state.x;
    panel_tick(1000);
    assert(pointer_state.x - x < 10);
    x = pointer_state.x;
    panel_tick(-5);
    panel_tick(0);
    assert(pointer_state.x == x);

    /* While gliding only the crosshair is painted, and damaged. */
    Rect e = panel_extent();
    assert(e.w < 60 && rect_holds(e, pointer_state.x - 12, pointer_state.y - 12, 25, 25));

    /* Closing, clicking or losing the keyboard stops it. */
    panel_key('\r');
    assert(!panel_visible() && !animating && clicks == 1);
    stopped = moves;
    panel_tick(0.05);
    panel_key_up('l');
    assert(moves == stopped);
    panel_open();
    panel_key('j');
    assert(animating);
    frontmost = false;
    panel_tick(0.01);
    assert(!animating);
    frontmost = true;
    panel_key('j');
    panel_key('l');
    panel_key_up(0);
    assert(!animating);
    panel_key(27);

    /* The time across is the same on any display and at any frame rate. */
    double secs[3];
    const double widths[3] = { 1280, 2560, 5120 }, dts[3] = { 1 / 60.0, 1 / 144.0, 1 / 240.0 };
    for (int i = 0; i < 3; i++) {
        reset();
        g_ops = &ops;
        screen_state = (Rect){ 0, 0, widths[i], 800 };
        scope_state.x = scope_state.y = 0;
        scope_state.w = widths[i];
        scope_state.h = 800;
        pointer_state = (Point){ 0, 400 };
        panel_open();
        panel_key('l');
        for (secs[i] = 0; pointer_state.x < widths[i] - 1; secs[i] += dts[i])
            panel_tick(dts[i]);
        assert(secs[i] > 1.2 && secs[i] < 1.7);
        panel_close();
    }
    assert(secs[0] - secs[2] < 0.05 && secs[2] - secs[0] < 0.05);
}

static void
test_undo(void)
{
    reset();
    panel_open();
    CurukBox l0 = panel_region();
    panel_key('a');
    CurukBox l1 = panel_region();
    panel_key('e');
    CurukBox l2 = panel_region();
    panel_key('d');
    CurukBox l3 = panel_region();
    assert(l3.w < l2.w && l2.h < l1.h);
    panel_key(127);
    CurukBox u = panel_region();
    assert(u.x == l2.x && u.y == l2.y && u.w == l2.w && u.h == l2.h);
    panel_key(8);
    u = panel_region();
    assert(u.x == l1.x && u.y == l1.y && u.w == l1.w && u.h == l1.h);
    /* Nudges do not consume the undo stack: one Backspace still goes to l0. */
    panel_key(0x84);
    panel_key(0x82);
    panel_key('d');
    panel_key(0x83);
    panel_key(127); /* undoes the second 'd' and restores the l1 centre */
    u = panel_region();
    assert(u.x == l1.x && u.y == l1.y && u.w == l1.w && u.h == l1.h);
    panel_key(127);
    u = panel_region();
    assert(u.x == l0.x && u.y == l0.y && u.w == l0.w && u.h == l0.h);
    /* No letters left: Enter does nothing, Backspace is a no-op. */
    panel_key(127);
    panel_key('\r');
    assert(panel_visible() && clicks == 0 && scrolls == 0 && moves == 3);
}

static void
test_escape_cancels(void)
{
    reset();
    panel_open();
    press("fr");
    panel_key(0x84);
    panel_key(27);
    assert(!panel_visible() && g_mode == MODE_IDLE && releases == 1 && hides == 1);
    /* Keys after close are ignored. */
    panel_key('\r');
    panel_key('j');
    panel_key(KEY_PAGE_DOWN);
    assert(clicks == 0 && scrolls == 0 && moves == 1);
}

static void
test_scroll(void)
{
    reset();
    g_cfg.scroll_step = 3;
    panel_open();
    /* Initial aim = window centre 300, 250; scroll keys work immediately. */
    panel_key(KEY_PAGE_DOWN);
    assert(scrolls == 1 && last_dx == 0 && last_dy == 3 && clicks == 0);
    assert(moves == 1 && last_move_x == 300 && last_move_y == 250);
    panel_key(KEY_PAGE_DOWN);
    assert(scrolls == 2 && last_dy == 3);
    panel_key(KEY_PAGE_UP);
    assert(scrolls == 3 && last_dx == 0 && last_dy == -3);
    /* Shift and a movement key scroll that way, from the same point. */
    const struct { int key; double dx, dy; } way[] = {
        { 'h', -3, 0 }, { 'j', 0, 3 }, { 'k', 0, -3 }, { 'L', 3, 0 },
        { KEY_LEFT, -3, 0 }, { KEY_DOWN, 0, 3 }, { KEY_UP, 0, -3 }, { KEY_RIGHT, 3, 0 },
    };
    for (int i = 0; i < 8; i++) {
        panel_key(way[i].key | KEY_SHIFT);
        assert(scrolls == 4 + i && last_dx == way[i].dx && last_dy == way[i].dy);
    }
    scrolls = moves = 3;
    /* The aim is preserved across scrolls: moves keep going to that point. */
    assert(last_move_x == 300 && last_move_y == 250 && moves == scrolls);
    /* After letters + nudge, scroll aims at the displayed crosshair. */
    panel_key('a');
    panel_key(0x84);
    panel_key('d');
    panel_key(0x82);
    CurukBox r = panel_region();
    panel_key(KEY_PAGE_DOWN);
    assert(scrolls == 4 && last_dx == 0 && last_dy == 3);
    assert(last_move_x == r.x + r.w / 2 && last_move_y == r.y + r.h / 2 + 1);
    /* Config step is honoured. */
    g_cfg.scroll_step = 7;
    panel_key(KEY_PAGE_DOWN);
    assert(scrolls == 5 && last_dy == 7 && clicks == 0 && panel_visible());
    /* Digits multiply the next scroll or nudge only, and are capped. */
    press("5\x86");
    assert(last_dy == 35);
    press("\x86");
    assert(last_dy == 7);
    press("12\x85");
    assert(last_dy == -84);
    press("99999\x86");
    assert(last_dy == 7 * 99);
    scrolls = 9;
    /* Junk keys (unbound characters, Tab, space) do nothing. */
    press("\t 127;,");
    assert(scrolls == 9 && clicks == 0);
    panel_key(27);
    assert(!panel_visible());
}

static void
test_initial_aim_uses_cursor_inside_window(void)
{
    reset();
    pointer_state = (Point){ 250, 200 };
    panel_open();
    panel_key(KEY_PAGE_DOWN);
    assert(scrolls == 1 && moves == 1);
    assert(last_move_x == 250 && last_move_y == 200);
    panel_key(27);

    /* Cursor outside the window falls back to the window centre. */
    reset();
    pointer_state = (Point){ 700, 500 };
    panel_open();
    panel_key(KEY_PAGE_UP);
    assert(moves == 1 && last_move_x == 300 && last_move_y == 250);
    panel_key(27);
    panel_key('\r');
    assert(clicks == 0);
}

static void
test_scope_guard(void)
{
    reset();
    panel_open();
    panel_key('a');
    snprintf(scope_state.app, sizeof scope_state.app, "other.app");
    panel_key('\r');
    assert(clicks == 0 && moves == 0 && !panel_visible());

    reset();
    panel_open();
    panel_key('a');
    scope_state.x = 140;
    panel_key('\r');
    assert(clicks == 0 && moves == 0 && !panel_visible());

    reset();
    panel_open();
    panel_key('a');
    scope_state.w = 500;
    panel_key('\r');
    assert(clicks == 0 && moves == 0 && !panel_visible());

    reset();
    panel_open();
    panel_key('a');
    scope_state.identity = 9;
    panel_key('\r');
    assert(clicks == 0 && moves == 0 && !panel_visible());

    reset();
    panel_open();
    panel_key('a');
    scope_present = false;
    panel_key('\r');
    assert(clicks == 0 && moves == 0 && !panel_visible());

    /* Scroll is guarded the same way. */
    reset();
    panel_open();
    panel_key('a');
    scope_state.pid = 8;
    panel_key(KEY_PAGE_DOWN);
    assert(scrolls == 0 && moves == 0 && !panel_visible());

    reset();
    panel_open();
    scope_state.identity = 9;
    panel_key('h');
    assert(scrolls == 0 && moves == 0 && !panel_visible());

    /* Not frontmost: keys ignored. */
    reset();
    panel_open();
    panel_key('a');
    frontmost = false;
    panel_key('\r');
    panel_key('j');
    panel_key(KEY_PAGE_DOWN);
    assert(clicks == 0 && moves == 0 && scrolls == 0 && panel_visible());
    frontmost = true;
    panel_key('\r');
    assert(clicks == 1 && moves == 0);
}

static void
test_open_guards(void)
{
    reset();
    snprintf(g_cfg.excluded_apps[0], sizeof g_cfg.excluded_apps[0], "demo.app");
    g_cfg.excluded_count = 1;
    panel_open();
    assert(!panel_visible() && grabs == 0 && shows == 0);
    assert_mouse_untouched();

    reset();
    scope_present = false;
    panel_open();
    assert(!panel_visible() && g_mode == MODE_IDLE && grabs == 0 && shows == 0);

    reset();
    scope_state.identity = 0;
    panel_open();
    assert(!panel_visible() && grabs == 0 && shows == 0);

    reset();
    screen_state = (Rect){ 0, 0, 0, 0 };
    panel_open();
    assert(!panel_visible() && grabs == 0 && shows == 0);

    /* X11 without _NET_WM_PID: pid 0 is accepted with stable identity. */
    reset();
    scope_state.pid = 0;
    panel_open();
    assert(panel_visible() && grabs == 1 && shows == 1);
    panel_key(KEY_PAGE_DOWN);
    assert(scrolls == 1 && last_move_x == 300 && last_move_y == 250);
    panel_close();
    assert(releases == 1 && hides == 1);
}

static void
test_draw_and_toggle_close(void)
{
    reset();
    panel_open();
    assert(draws == 1);
    panel_draw(screen_state);
    panel_key('a');
    assert(draws == 2);
    panel_draw(screen_state);
    panel_key(27);
    assert(draws == 2);
    panel_open(); /* reopen via toggle */
    press("qqq");
    panel_draw(screen_state);
    /* Reopening again closes (toggle). */
    panel_open();
    assert(!panel_visible() && releases == 2 && hides == 2);
    assert(clicks == 0 && scrolls == 0 && moves == 0);

    /* Scroll, clamped nudges, undo, junk keys and ASCII guards do not redraw. */
    reset();
    pointer_state = (Point){ 100, 100 };
    panel_open();
    assert(draws == 1);
    press("\x85\x86\x85\x86");
    assert(draws == 1 && scrolls == 4 && moves == 4);
    panel_key(0x81);
    panel_key(0x83);
    press(" \t;,");
    assert(draws == 1);
    panel_key(0x80);
    press("\xc3\xa9");
    assert(draws == 1);
    /* A real nudge, letter and undo each redraw once. */
    panel_key('a');
    assert(draws == 2);
    panel_key(0x81);
    assert(draws == 3);
    panel_key(0x84);
    assert(draws == 4);
    panel_key(127);
    assert(draws == 5);
    panel_key(8);
    assert(draws == 5);
    panel_key(27);
    assert(!panel_visible() && draws == 5);
}

static void
test_undo_bound_and_noops(void)
{
    /* Subdivision stops at 1px: a 1x1 cell refuses further letters as no-ops. */
    reset();
    scope_state.w = 5;
    scope_state.h = 4;
    panel_open();
    press("qwertasdfg"); /* 5 cols then 2 rows -> 1x1 */
    CurukBox one = panel_region();
    int before = draws;
    assert(one.w == 1 && one.h == 1);
    press("qwe");
    CurukBox still = panel_region();
    assert(still.x == one.x && still.y == one.y && still.w == one.w && still.h == one.h);
    assert(draws == before);
    panel_key(27);
    assert(!panel_visible());
    reset();
    panel_open();
    CurukBox root = panel_region();
    /* Undo drains the whole stack without underflow. */
    for (int i = 0; i < PANEL_REGIONS + 2; i++)
        panel_key(127);
    CurukBox back = panel_region();
    assert(back.x == root.x && back.y == root.y && back.w == root.w && back.h == root.h);
    /* Enter after undo back to root does nothing. */
    panel_key('\r');
    assert(panel_visible() && clicks == 0 && moves == 0);
    panel_key(27);
    assert(!panel_visible());
}

static void
test_window_clipped_to_screen(void)
{
    reset();
    /* Window hangs off the left/top edge: grid clips to the display. */
    scope_state.x = -50;
    scope_state.y = -40;
    scope_state.w = 300;
    scope_state.h = 200;
    panel_open();
    CurukBox r = panel_region();
    assert(r.x == 0 && r.y == 0 && r.w == 250 && r.h == 160);
    panel_key(27);
}

static void
test_display_follows_window_not_cursor(void)
{
    reset();
    /* Window on a second display; the core must ask for that display. */
    screen_state = (Rect){ 1920, 0, 1280, 800 };
    scope_state.x = 2000;
    scope_state.y = 100;
    scope_state.w = 400;
    scope_state.h = 300;
    panel_open();
    assert(screen_at.x == 2200 && screen_at.y == 250);
    assert(shown_screen.x == 1920 && shown_screen.w == 1280);
    CurukBox r = panel_region();
    assert(r.x == 2000 && r.y == 100 && r.w == 400 && r.h == 300);
    panel_key(27);
}

static Rect heads[2] = { { 0, 0, 800, 600 }, { 800, -100, 1000, 800 } };
static int head_count;
static void mock_head_at(Point at, Rect *r) { *r = heads[head_count > 1 && at.x >= 800]; }
static int mock_heads(Rect *out, int max)
{
    int n = head_count < max ? head_count : max;
    memcpy(out, heads, (size_t)n * sizeof *out);
    return n;
}

/* Desktop backends: the grid covers the display under the cursor. */
static void
test_display_grid(void)
{
    char drag[2] = { DRAG_KEY, 0 };
    struct platform_ops ops = test_ops;
    ops.scope_is_output = false;
    ops.screen_bounds = mock_head_at;
    ops.screens = mock_heads;
    head_count = 2;

    /* Whole display, not the 400x300 window; the aim starts at the cursor. */
    reset();
    g_ops = &ops;
    panel_open();
    CurukBox r = panel_region();
    assert(r.x == 0 && r.y == 0 && r.w == 800 && r.h == 600);
    panel_key(KEY_PAGE_DOWN);
    assert(scrolls == 1 && last_move_x == 700 && last_move_y == 500);
    /* Focus moving to another window does not cancel. */
    panel_key('q');
    scope_state.identity = 9;
    scope_state.x = 140;
    panel_key('\r');
    assert(clicks == 1 && last_click_x == 80 && last_click_y == 75);

    /* An empty desktop has no focused window; the grid still opens and clicks. */
    reset();
    g_ops = &ops;
    scope_present = false;
    panel_open();
    press("q\r");
    assert(clicks == 1 && !panel_visible());

    /* An excluded app blocks opening, and acting once it takes focus. */
    reset();
    g_ops = &ops;
    scope_state.excluded = true;
    panel_open();
    assert(!panel_visible() && grabs == 0 && shows == 0);
    scope_state.excluded = false;
    panel_open();
    panel_key('q');
    scope_state.excluded = true;
    panel_key('\r');
    assert(clicks == 0 && moves == 0 && !panel_visible());

    /* Space cycles displays, drops chosen letters and wraps around. */
    reset();
    g_ops = &ops;
    panel_open();
    press("q ");
    r = panel_region();
    assert(r.x == 800 && r.y == -100 && r.w == 1000 && r.h == 800);
    assert(shows == 2 && shown_screen.x == 800 && moves == 0);
    panel_key('\r');
    assert(clicks == 0 && panel_visible());
    press("q\r");
    assert(clicks == 1 && last_click_x == 900 && last_click_y == 0);
    panel_open();
    press("  ");
    assert(panel_region().x == 800); /* the click left the cursor on head 2 */
    panel_key(27);

    /* A drag can end on another display. */
    reset();
    g_ops = &ops;
    panel_open();
    panel_key('q');
    press(drag);
    press(" q\r");
    assert(drags == 1 && last_drag_x0 == 80 && last_drag_y0 == 75);
    assert(last_drag_x1 == 900 && last_drag_y1 == 0);

    /* A display layout change cancels without any mouse effect. */
    reset();
    g_ops = &ops;
    panel_open();
    panel_key('q');
    heads[0].w = 1024;
    panel_key('\r');
    heads[0].w = 800;
    assert(clicks == 0 && moves == 0 && !panel_visible());

    /* One display: Space is a no-op. */
    head_count = 1;
    reset();
    g_ops = &ops;
    panel_open();
    int before = draws;
    panel_key(' ');
    assert(draws == before && shows == 1 && panel_region().w == 800);
    panel_key(27);
}

static void
test_repeat_and_stay_open(void)
{
    char drag[2] = { DRAG_KEY, 0 };
    /* Nothing to repeat yet: '.' is a no-op and the grid stays. */
    reset();
    panel_open();
    press(".");
    assert(panel_visible() && clicks == 0);
    /* ';' needs a letter, clicks, and hands back the full grid. */
    press(";");
    assert(clicks == 0 && panel_visible());
    press("t;");
    assert(clicks == 1 && last_btn == MOUSE_LEFT && last_click_x == 460 && last_click_y == 137);
    assert(panel_visible() && panel_region().w == 400 && hides == 0);
    press("\x86"); /* the aim stays on the clicked point */
    assert(last_move_x == 460 && last_move_y == 137);
    press("ta;q\r");
    assert(clicks == 3 && last_click_x == 140 && last_click_y == 137 && !panel_visible());
    /* '.' repeats the kind and the point, from a fresh grid, and closes. */
    panel_open();
    press(".");
    assert(clicks == 4 && last_click_x == 140 && last_btn == MOUSE_LEFT && !panel_visible());
    panel_open();
    press("tm");
    panel_open();
    press(".");
    assert(clicks == 6 && last_btn == MOUSE_RIGHT && last_click_x == 460);
    panel_open();
    press("qy");
    panel_open();
    press(".");
    assert(dclicks == 2 && last_dclick_x == 140);
    panel_open();
    press("t");
    press(drag);
    press("q;.\r"); /* ';' and '.' are inert while a drag is anchored */
    panel_open();
    press(".");
    assert(drags == 2 && last_drag_x0 == 460 && last_drag_x1 == 140 && clicks == 6);
    /* Scope loss and a point that is off every display send nothing. */
    panel_open();
    scope_state.identity = 9;
    press(".");
    assert(drags == 2 && !panel_visible());
    scope_state.identity = 3;
    screen_state = (Rect){ 0, 0, 300, 600 };
    panel_open();
    press(".");
    assert(drags == 2 && !panel_visible());
    /* Counted nudges move that many pixels and stop at the edge. */
    reset();
    panel_open();
    press("t20");
    panel_key(0x83);
    press("99");
    panel_key(0x81);
    press("\r");
    assert(last_click_x == 440 && last_click_y == 100);
}

static char drawn[256];
static void mock_text(double x, double y, const char *text, uint32_t c, double size)
{
    (void)x; (void)y; (void)c; (void)size;
    strncat(drawn, text, sizeof drawn - strlen(drawn) - 1);
}
static void mock_fill(Rect r, uint32_t c) { (void)r; (void)c; }
static void mock_rect(Rect r, uint32_t c, double w) { (void)r; (void)c; (void)w; }
static bool mock_label(char us, char out[CURUK_LABEL_MAX])
{
    if (us == 'q') { memcpy(out, "\xd0\xb9", 3); return true; } /* Cyrillic */
    if (us == 'w') { out[0] = '\0'; return true; }
    return false;
}

/* Labels come from the layout, falling back to the US character. */
static void
test_layout_labels(void)
{
    int row, col;
    assert(us_position(';', &row, &col) && row == 2 && col == 9);
    assert(us_position('1', &row, &col) && row == 0 && col == 0);
    assert(!us_position('Q', &row, &col) && !us_position(0, &row, &col));
    for (const char *k = PANEL_KEYS "hjklmy;."; *k; k++)
        assert(us_position(*k, &row, &col)); /* every grid key has a position */
    platform_draw_set(mock_fill, mock_rect, mock_text);
    reset();
    struct platform_ops ops = test_ops;
    ops.key_label = mock_label;
    g_ops = &ops;
    panel_open();
    drawn[0] = '\0';
    panel_draw(screen_state);
    assert(strcmp(drawn, "\xd0\xb9" "wertasdfgzxcvbnuiop") == 0);
    panel_close();
    g_ops = &test_ops;
}

int
main(void)
{
#ifndef _WIN32
    /* ipc_endpoint() caches its first answer: pin it to a private dir before
       any test asks, so no test can reach a real daemon's socket. */
#ifndef __APPLE__
    test_ipc_private_dir();
#endif
    static char runtime[] = "/tmp/curuk-core-run-XXXXXX";
    assert(mkdtemp(runtime) != NULL);
    assert(setenv("XDG_RUNTIME_DIR", runtime, 1) == 0);
    assert(strncmp(ipc_endpoint(), runtime, strlen(runtime)) == 0);
#endif
    test_config();
    test_config_write();
    test_reload();
    test_settings_save();
    test_ipc_parse();
    test_hotkey_parse();
    test_ipc_liveness();
#ifndef _WIN32
    test_ipc_late_command();
    test_ipc_burst();
    test_ipc_slow_client();
    test_ipc_stop_keeps_foreign_file();
    test_ipc_start_race();
#endif
    test_nearest_screen();
    test_labels();
    test_two_step_and_case();
    test_partition();
    test_enter_any_depth_and_clicks_current_aim();
    test_secondary_and_double_click();
    test_drag();
    test_extent_covers_drawing();
    test_arrows_any_depth_and_clamp();
    test_glide();
    test_undo();
    test_escape_cancels();
    test_scroll();
    test_initial_aim_uses_cursor_inside_window();
    test_scope_guard();
    test_open_guards();
    test_draw_and_toggle_close();
    test_undo_bound_and_noops();
    test_window_clipped_to_screen();
    test_display_follows_window_not_cursor();
    test_display_grid();
    test_repeat_and_stay_open();
    test_layout_labels();
#ifndef _WIN32
    char lock[128];
    snprintf(lock, sizeof lock, "%s.lock", ipc_endpoint());
    assert(unlink(lock) == 0);
    assert(rmdir(runtime) == 0);
#endif
    puts("core tests passed");
    return 0;
}
