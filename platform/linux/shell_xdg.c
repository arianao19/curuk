/*
 * shell_xdg.c - desktop integration for Linux and the BSDs, X11 or Wayland.
 *
 * Always: `curuk install` (desktop entry + icon, XDG base dirs), XDG
 * autostart, hotkey syntax check. With CURUK_WITH_GTK=1 also: a
 * StatusNotifierItem tray icon with a dbusmenu menu and freedesktop
 * notifications (GDBus, on their own thread; menu actions reach the daemon
 * through its IPC socket), and a GTK 3 settings window.
 */
#ifdef __linux__
#define _GNU_SOURCE
#endif
#include "config.h"
#include "curuk.h"
#include "curuk_icon.h"
#include "ipc.h"
#include "log.h"
#include "shell.h"
#include "shell_xdg.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__FreeBSD__) || defined(__DragonFly__)
#include <sys/types.h>
#include <sys/sysctl.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif
#define EXEC_MAX (2 * PATH_MAX + 32)
#define ENTRY_MAX (2 * EXEC_MAX + 1024)

/* ── paths ─────────────────────────────────────────────────────────────── */

static bool
base_dir(char *out, size_t size, const char *env, const char *fallback)
{
    const char *v = getenv(env);
    if (v && v[0] == '/')
        return snprintf(out, size, "%s", v) < (int)size;
    const char *home = getenv("HOME");
    return home && home[0] == '/' && snprintf(out, size, "%s/%s", home, fallback) < (int)size;
}

static bool
join(char *out, size_t size, const char *a, const char *b)
{
    int n = snprintf(out, size, "%s/%s", a, b);
    return n > 0 && (size_t)n < size;
}

static bool
mkdirs(const char *path)
{
    char dir[PATH_MAX];
    if (snprintf(dir, sizeof dir, "%s", path) >= (int)sizeof dir)
        return false;
    for (char *p = dir + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        bool ok = mkdir(dir, 0755) == 0 || errno == EEXIST;
        *p = '/';
        if (!ok)
            return false;
    }
    return true;
}

/* Write next to the target, then rename: never a half-written file. */
static bool
write_file(const char *path, const char *text)
{
    char tmp[PATH_MAX];
    if (!mkdirs(path) || snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp)
        return false;
    FILE *f = fopen(tmp, "w");
    if (!f)
        return false;
    bool ok = fputs(text, f) >= 0;
    ok = fclose(f) == 0 && ok;
    if (ok && rename(tmp, path) == 0)
        return true;
    remove(tmp);
    return false;
}

/* Absolute path of this executable, or "" when the system cannot say. */
static void
self_path(char *out, size_t size)
{
    out[0] = '\0';
#if defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", out, size - 1);
    out[n > 0 ? n : 0] = '\0';
#elif defined(__NetBSD__)
    ssize_t n = readlink("/proc/curproc/exe", out, size - 1);
    out[n > 0 ? n : 0] = '\0';
#elif defined(__FreeBSD__) || defined(__DragonFly__)
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
    size_t len = size;
    if (sysctl(mib, 4, out, &len, NULL, 0) != 0)
        out[0] = '\0';
#else
    (void)size; /* OpenBSD has no own-path API: Exec= falls back to PATH */
#endif
}

/* Exec= value per the Desktop Entry spec. Paths needing the spec's escape
   rules ($ ` " \ %) are not quoted by hand: fall back to PATH lookup. */
static void
exec_line(char *out, size_t size, const char *config_path, const char *command)
{
    char exe[PATH_MAX];
    self_path(exe, sizeof exe);
    if (!exe[0] || strpbrk(exe, "\"`$\\%\n"))
        snprintf(exe, sizeof exe, "curuk");
    int n = snprintf(out, size, "\"%s\"", exe);
    const char *def = config_default_path();
    if (config_path && (!def || strcmp(config_path, def) != 0) && !strpbrk(config_path, "\"`$\\%\n"))
        n += snprintf(out + n, size - (size_t)n, " -c \"%s\"", config_path);
    if (command && (size_t)n < size)
        snprintf(out + n, size - (size_t)n, " %s", command);
}

static void
desktop_entry(char *out, size_t size, const char *config_path, bool autostart)
{
    char exec[EXEC_MAX], settings[EXEC_MAX];
    exec_line(exec, sizeof exec, config_path, NULL);
    exec_line(settings, sizeof settings, config_path, "settings");
    snprintf(out, size,
             "[Desktop Entry]\n"
             "Type=Application\n"
             "Version=1.0\n"
             "Name=Curuk\n"
             "GenericName=Keyboard Mouse Grid\n"
             "Comment=Point and click anywhere from the keyboard\n"
             "Exec=%s\n"
             "Icon=curuk\n"
             "Terminal=false\n"
             "Categories=Utility;Accessibility;\n"
             "Keywords=mouse;keyboard;grid;click;pointer;\n"
             "StartupNotify=false\n"
             "StartupWMClass=curuk\n"
             "X-GNOME-UsesNotifications=true\n"
             "%s"
             "Actions=Settings;\n"
             "\n"
             "[Desktop Action Settings]\n"
             "Name=Settings\n"
             "Exec=%s\n",
             exec, autostart ? "X-GNOME-Autostart-enabled=true\n" : "", settings);
}

static bool
autostart_path(char *out, size_t size)
{
    char dir[PATH_MAX];
    return base_dir(dir, sizeof dir, "XDG_CONFIG_HOME", ".config") &&
           join(out, size, dir, "autostart/" CURUK_APP_ID ".desktop");
}

static bool
login_set(bool on, const char *config_path)
{
    char path[PATH_MAX], text[ENTRY_MAX];
    if (!autostart_path(path, sizeof path))
        return false;
    if (!on)
        return unlink(path) == 0 || errno == ENOENT;
    desktop_entry(text, sizeof text, config_path, true);
    return write_file(path, text);
}

int
platform_install(bool install, const char *config_path)
{
    char data[PATH_MAX], app[PATH_MAX], icon[PATH_MAX], text[ENTRY_MAX];
    if (!base_dir(data, sizeof data, "XDG_DATA_HOME", ".local/share") ||
        !join(app, sizeof app, data, "applications/" CURUK_APP_ID ".desktop") ||
        !join(icon, sizeof icon, data, "icons/hicolor/scalable/apps/curuk.svg")) {
        fprintf(stderr, "curuk: HOME is not set\n");
        return 1;
    }
    if (!install) {
        bool ok = (unlink(app) == 0 || errno == ENOENT) && (unlink(icon) == 0 || errno == ENOENT) &&
                  login_set(false, config_path);
        printf(ok ? "Removed Curuk from the app launcher and from autostart.\n"
                  : "Could not remove every Curuk launcher file.\n");
        return ok ? 0 : 1;
    }
    desktop_entry(text, sizeof text, config_path, false);
    if (!write_file(icon, CURUK_ICON_SVG) || !write_file(app, text)) {
        fprintf(stderr, "curuk: cannot write %s: %s\n", app, strerror(errno));
        return 1;
    }
    printf("Added Curuk to the app launcher (%s).\nStart at login is in Settings.\n", app);
    return 0;
}

bool
xdg_hotkey_valid(const char *keys)
{
    static const char *const mods[] = { "ctrl", "control", "alt", "option", "shift", "super", "cmd", "win" };
    const char *p = keys;
    if (!p || !*p)
        return false;
    for (;;) {
        const char *plus = strchr(p, '+');
        size_t n = plus ? (size_t)(plus - p) : strlen(p);
        if (!n || n >= KEY_MAX)
            return false;
        if (!plus)
            return true; /* the key itself; the backend resolves the keysym */
        bool known = false;
        for (size_t i = 0; i < sizeof mods / sizeof *mods; i++)
            known |= strlen(mods[i]) == n && strncasecmp(p, mods[i], n) == 0;
        if (!known)
            return false;
        p = plus + 1;
    }
}

#ifndef CURUK_WITH_GTK

void xdg_shell_start(void) {}
void xdg_shell_stop(void) {}
void xdg_shell_tray_show(bool show) { (void)show; }
void xdg_shell_notify(const char *title, const char *body) { (void)title; (void)body; }
int platform_settings(const char *config_path) { return curuk_settings_text(config_path); }

#else /* CURUK_WITH_GTK */

#include <gio/gio.h>
#include <gtk/gtk.h>

static bool
login_enabled(void)
{
    char path[PATH_MAX];
    return autostart_path(path, sizeof path) && access(path, F_OK) == 0;
}

static void
open_config_file(const char *config_path)
{
    if (!config_path)
        return;
    if (access(config_path, F_OK) != 0) {
        Config d;
        config_defaults(&d);
        char q[KEY_MAX * 2 + 3];
        if (!config_quote(d.kb_open, q, sizeof q) || !config_set(config_path, "keybindings", "open", q))
            return;
    }
    GFile *file = g_file_new_for_path(config_path);
    char *uri = g_file_get_uri(file);
    GError *err = NULL;
    if (!g_app_info_launch_default_for_uri(uri, NULL, &err)) {
        /* .toml may have no handler: any text editor will do. */
        g_clear_error(&err);
        GAppInfo *text = g_app_info_get_default_for_type("text/plain", FALSE);
        GList one = { file, NULL, NULL };
        if (!text || !g_app_info_launch(text, &one, NULL, &err)) {
            LOG_ERR("cannot open %s: %s", config_path, err ? err->message : "no text editor");
            g_clear_error(&err);
        }
        if (text)
            g_object_unref(text);
    }
    g_free(uri);
    g_object_unref(file);
}

static void
spawn_settings(void)
{
    char exe[PATH_MAX];
    self_path(exe, sizeof exe);
    const char *argv[] = { exe[0] ? exe : "curuk", "-c", g_config_path ? g_config_path : "", "settings", NULL };
    if (!g_config_path) {
        argv[1] = "settings";
        argv[2] = NULL;
    }
    GError *err = NULL;
    if (!g_spawn_async(NULL, (char **)argv, NULL, exe[0] ? 0 : G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &err)) {
        LOG_ERR("cannot start settings: %s", err->message);
        g_error_free(err);
    }
}

/* ── tray: StatusNotifierItem + com.canonical.dbusmenu ─────────────────── */

static const char SNI_XML[] =
    "<node><interface name='org.kde.StatusNotifierItem'>"
    "<property name='Category' type='s' access='read'/>"
    "<property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='WindowId' type='i' access='read'/>"
    "<property name='IconName' type='s' access='read'/>"
    "<property name='IconThemePath' type='s' access='read'/>"
    "<property name='IconPixmap' type='a(iiay)' access='read'/>"
    "<property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/>"
    "<property name='Menu' type='o' access='read'/>"
    "<method name='ContextMenu'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='Activate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='SecondaryActivate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='Scroll'><arg type='i' direction='in'/><arg type='s' direction='in'/></method>"
    "<signal name='NewIcon'/><signal name='NewTitle'/><signal name='NewToolTip'/>"
    "<signal name='NewStatus'><arg type='s'/></signal>"
    "</interface></node>";

static const char MENU_XML[] =
    "<node><interface name='com.canonical.dbusmenu'>"
    "<property name='Version' type='u' access='read'/>"
    "<property name='TextDirection' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='IconThemePath' type='as' access='read'/>"
    "<method name='GetLayout'><arg type='i' direction='in'/><arg type='i' direction='in'/>"
    "<arg type='as' direction='in'/><arg type='u' direction='out'/><arg type='(ia{sv}av)' direction='out'/></method>"
    "<method name='GetGroupProperties'><arg type='ai' direction='in'/><arg type='as' direction='in'/>"
    "<arg type='a(ia{sv})' direction='out'/></method>"
    "<method name='GetProperty'><arg type='i' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='v' direction='out'/></method>"
    "<method name='Event'><arg type='i' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='v' direction='in'/><arg type='u' direction='in'/></method>"
    "<method name='EventGroup'><arg type='a(isvu)' direction='in'/><arg type='ai' direction='out'/></method>"
    "<method name='AboutToShow'><arg type='i' direction='in'/><arg type='b' direction='out'/></method>"
    "<method name='AboutToShowGroup'><arg type='ai' direction='in'/><arg type='ai' direction='out'/>"
    "<arg type='ai' direction='out'/></method>"
    "<signal name='LayoutUpdated'><arg type='u'/><arg type='i'/></signal>"
    "<signal name='ItemsPropertiesUpdated'><arg type='a(ia{sv})'/><arg type='a(ias)'/></signal>"
    "<signal name='ItemActivationRequested'><arg type='i'/><arg type='u'/></signal>"
    "</interface></node>";

enum { M_ROOT, M_VERSION, M_SEP1, M_OPEN, M_SETTINGS, M_CONFIG, M_SEP2, M_QUIT, M_COUNT };

static GMainContext *shell_ctx;
static GThread *shell_thread;
static GMainLoop *shell_loop;
static GDBusConnection *bus;
static GDBusNodeInfo *sni_info, *menu_info;
static guint sni_obj, menu_obj, name_own, watcher_watch;
static char sni_name[64];
static bool tray_wanted, watcher_missing_logged;
static guint menu_revision = 1;

static GVariant *
menu_props(int id)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    char label[96];
    switch (id) {
    case M_ROOT:
        g_variant_builder_add(&b, "{sv}", "children-display", g_variant_new_string("submenu"));
        break;
    case M_SEP1: case M_SEP2:
        g_variant_builder_add(&b, "{sv}", "type", g_variant_new_string("separator"));
        break;
    case M_VERSION:
        snprintf(label, sizeof label, "Curuk %s", CURUK_VERSION);
        g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(label));
        g_variant_builder_add(&b, "{sv}", "enabled", g_variant_new_boolean(FALSE));
        break;
    case M_OPEN:
        g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string("Open _Grid"));
        break;
    case M_SETTINGS:
        g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string("_Settings…"));
        break;
    case M_CONFIG:
        g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string("Open _Config File"));
        break;
    case M_QUIT:
        g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string("_Quit Curuk"));
        break;
    default:
        break;
    }
    return g_variant_builder_end(&b);
}

static GVariant *
menu_layout(int id, int depth)
{
    GVariantBuilder kids;
    g_variant_builder_init(&kids, G_VARIANT_TYPE("av"));
    if (id == M_ROOT && depth != 0)
        for (int i = M_ROOT + 1; i < M_COUNT; i++)
            g_variant_builder_add(&kids, "v", menu_layout(i, depth - 1));
    return g_variant_new("(i@a{sv}av)", id, menu_props(id), &kids);
}

static void
menu_activate(int id)
{
    switch (id) {
    case M_OPEN: ipc_send_command("panel"); break;
    case M_SETTINGS: spawn_settings(); break;
    case M_CONFIG: open_config_file(g_config_path); break;
    case M_QUIT: ipc_send_command("quit"); break;
    default: break;
    }
}

static void
menu_call(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *method,
          GVariant *params, GDBusMethodInvocation *inv, gpointer ud)
{
    (void)c; (void)sender; (void)path; (void)iface; (void)ud;
    if (strcmp(method, "GetLayout") == 0) {
        gint parent, depth;
        g_variant_get(params, "(ii^a&s)", &parent, &depth, NULL);
        if (parent < 0 || parent >= M_COUNT) {
            g_dbus_method_invocation_return_dbus_error(inv, "com.canonical.dbusmenu.Error", "no such item");
            return;
        }
        g_dbus_method_invocation_return_value(inv, g_variant_new("(u@(ia{sv}av))", menu_revision,
                                                                 menu_layout(parent, depth)));
    } else if (strcmp(method, "GetGroupProperties") == 0) {
        GVariantIter *ids;
        gint id;
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a(ia{sv})"));
        g_variant_get(params, "(ai^a&s)", &ids, NULL);
        while (g_variant_iter_next(ids, "i", &id))
            if (id >= 0 && id < M_COUNT)
                g_variant_builder_add(&b, "(i@a{sv})", id, menu_props(id));
        g_variant_iter_free(ids);
        g_dbus_method_invocation_return_value(inv, g_variant_new("(a(ia{sv}))", &b));
    } else if (strcmp(method, "GetProperty") == 0) {
        gint id;
        const char *name;
        g_variant_get(params, "(i&s)", &id, &name);
        GVariant *props = menu_props(id >= 0 && id < M_COUNT ? id : M_ROOT);
        GVariant *v = g_variant_lookup_value(props, name, NULL);
        g_variant_unref(g_variant_ref_sink(props));
        if (v)
            g_dbus_method_invocation_return_value(inv, g_variant_new("(v)", v));
        else
            g_dbus_method_invocation_return_dbus_error(inv, "com.canonical.dbusmenu.Error", "no such property");
        if (v)
            g_variant_unref(v);
    } else if (strcmp(method, "Event") == 0) {
        gint id;
        const char *event;
        g_variant_get(params, "(i&svu)", &id, &event, NULL, NULL);
        if (strcmp(event, "clicked") == 0)
            menu_activate(id);
        g_dbus_method_invocation_return_value(inv, NULL);
    } else if (strcmp(method, "EventGroup") == 0) {
        GVariantIter *events;
        gint id;
        const char *event;
        g_variant_get(params, "(a(isvu))", &events);
        while (g_variant_iter_next(events, "(i&svu)", &id, &event, NULL, NULL))
            if (strcmp(event, "clicked") == 0)
                menu_activate(id);
        g_variant_iter_free(events);
        g_dbus_method_invocation_return_value(inv, g_variant_new("(ai)", NULL));
    } else if (strcmp(method, "AboutToShow") == 0) {
        g_dbus_method_invocation_return_value(inv, g_variant_new("(b)", FALSE));
    } else if (strcmp(method, "AboutToShowGroup") == 0) {
        g_dbus_method_invocation_return_value(inv, g_variant_new("(aiai)", NULL, NULL));
    } else {
        g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", method);
    }
}

static GVariant *
menu_get(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *prop,
         GError **err, gpointer ud)
{
    (void)c; (void)sender; (void)path; (void)iface; (void)err; (void)ud;
    if (strcmp(prop, "Version") == 0) return g_variant_new_uint32(3);
    if (strcmp(prop, "TextDirection") == 0) return g_variant_new_string("ltr");
    if (strcmp(prop, "Status") == 0) return g_variant_new_string("normal");
    if (strcmp(prop, "IconThemePath") == 0) return g_variant_new_strv(NULL, 0);
    return NULL;
}

/* The icon as ARGB32 pixmaps (network byte order), so hosts show it even
   when `curuk install` has not put it in the icon theme. */
static GVariant *
icon_pixmaps(void)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a(iiay)"));
    static const int sizes[] = { 22, 32, 48, 64 };
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        GInputStream *in = g_memory_input_stream_new_from_data(CURUK_ICON_SVG, sizeof CURUK_ICON_SVG - 1, NULL);
        GdkPixbuf *pb = gdk_pixbuf_new_from_stream_at_scale(in, sizes[i], sizes[i], TRUE, NULL, NULL);
        g_object_unref(in);
        if (!pb || gdk_pixbuf_get_n_channels(pb) != 4) {
            if (pb)
                g_object_unref(pb);
            continue; /* no SVG loader: IconName still works after `curuk install` */
        }
        int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb), stride = gdk_pixbuf_get_rowstride(pb);
        const guchar *src = gdk_pixbuf_read_pixels(pb);
        guchar *argb = g_malloc((gsize)w * h * 4);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const guchar *s = src + y * stride + x * 4;
                guchar *d = argb + ((gsize)y * w + x) * 4;
                d[0] = s[3]; d[1] = s[0]; d[2] = s[1]; d[3] = s[2];
            }
        g_variant_builder_add(&b, "(ii@ay)", w, h,
                              g_variant_new_from_data(G_VARIANT_TYPE("ay"), argb, (gsize)w * h * 4, TRUE, g_free, argb));
        g_object_unref(pb);
    }
    return g_variant_builder_end(&b);
}

static GVariant *
sni_get(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *prop,
        GError **err, gpointer ud)
{
    (void)c; (void)sender; (void)path; (void)iface; (void)err; (void)ud;
    if (strcmp(prop, "Category") == 0) return g_variant_new_string("ApplicationStatus");
    if (strcmp(prop, "Id") == 0) return g_variant_new_string("curuk");
    if (strcmp(prop, "Title") == 0) return g_variant_new_string("Curuk");
    if (strcmp(prop, "Status") == 0) return g_variant_new_string("Active");
    if (strcmp(prop, "WindowId") == 0) return g_variant_new_int32(0);
    if (strcmp(prop, "IconName") == 0) return g_variant_new_string("curuk");
    if (strcmp(prop, "IconThemePath") == 0) return g_variant_new_string("");
    if (strcmp(prop, "IconPixmap") == 0) return icon_pixmaps();
    if (strcmp(prop, "ToolTip") == 0)
        return g_variant_new("(s@a(iiay)ss)", "curuk", g_variant_new_array(G_VARIANT_TYPE("(iiay)"), NULL, 0),
                             "Curuk", "Keyboard mouse grid");
    if (strcmp(prop, "ItemIsMenu") == 0) return g_variant_new_boolean(TRUE);
    if (strcmp(prop, "Menu") == 0) return g_variant_new_object_path("/MenuBar");
    return NULL;
}

static void
sni_call(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *method,
         GVariant *params, GDBusMethodInvocation *inv, gpointer ud)
{
    (void)c; (void)sender; (void)path; (void)iface; (void)params; (void)ud;
    /* Hosts that ignore ItemIsMenu send Activate on a left click. */
    if (strcmp(method, "Activate") == 0 || strcmp(method, "SecondaryActivate") == 0)
        spawn_settings();
    g_dbus_method_invocation_return_value(inv, NULL);
}

static void
watcher_registered(GObject *src, GAsyncResult *res, gpointer ud)
{
    (void)ud;
    GError *err = NULL;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
    if (r) {
        g_variant_unref(r);
        LOG_INFO("tray icon registered (%s)", sni_name);
    } else {
        LOG_WARN("tray icon not registered: %s", err->message);
        g_error_free(err);
    }
}

static void
watcher_appeared(GDBusConnection *c, const char *name, const char *owner, gpointer ud)
{
    (void)name; (void)owner; (void)ud;
    /* Also runs when the panel restarts: register again. */
    g_dbus_connection_call(c, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
                           "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem",
                           g_variant_new("(s)", sni_name), NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
                           watcher_registered, NULL);
}

static void
watcher_vanished(GDBusConnection *c, const char *name, gpointer ud)
{
    (void)c; (void)name; (void)ud;
    if (!watcher_missing_logged)
        LOG_WARN("no StatusNotifierWatcher on the session bus: tray icon hidden "
                 "(GNOME needs the AppIndicator extension); use the hotkey or `curuk settings`");
    watcher_missing_logged = true;
}

static void
tray_enable(void)
{
    static const GDBusInterfaceVTable sni_vt = { sni_call, sni_get, NULL, { 0 } };
    static const GDBusInterfaceVTable menu_vt = { menu_call, menu_get, NULL, { 0 } };
    if (!bus || sni_obj)
        return;
    GError *err = NULL;
    sni_obj = g_dbus_connection_register_object(bus, "/StatusNotifierItem", sni_info->interfaces[0], &sni_vt,
                                                NULL, NULL, &err);
    if (sni_obj)
        menu_obj = g_dbus_connection_register_object(bus, "/MenuBar", menu_info->interfaces[0], &menu_vt,
                                                     NULL, NULL, &err);
    if (!sni_obj || !menu_obj) {
        LOG_WARN("tray icon unavailable: %s", err ? err->message : "D-Bus");
        g_clear_error(&err);
        return;
    }
    snprintf(sni_name, sizeof sni_name, "org.kde.StatusNotifierItem-%ld-1", (long)getpid());
    name_own = g_bus_own_name_on_connection(bus, sni_name, G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL, NULL);
    watcher_watch = g_bus_watch_name_on_connection(bus, "org.kde.StatusNotifierWatcher",
                                                   G_BUS_NAME_WATCHER_FLAGS_NONE, watcher_appeared,
                                                   watcher_vanished, NULL, NULL);
}

static void
tray_disable(void)
{
    if (watcher_watch) g_bus_unwatch_name(watcher_watch);
    if (name_own) g_bus_unown_name(name_own);
    if (menu_obj) g_dbus_connection_unregister_object(bus, menu_obj);
    if (sni_obj) g_dbus_connection_unregister_object(bus, sni_obj);
    watcher_watch = name_own = menu_obj = sni_obj = 0;
}

static gboolean
apply_tray(gpointer ud)
{
    (void)ud;
    if (tray_wanted)
        tray_enable();
    else
        tray_disable();
    return G_SOURCE_REMOVE;
}

typedef struct { char *title, *body; } Note;

static void
note_free(gpointer p)
{
    Note *n = p;
    g_free(n->title);
    g_free(n->body);
    g_free(n);
}

static gboolean
send_note(gpointer p)
{
    Note *n = p;
    if (!bus)
        return G_SOURCE_REMOVE;
    GVariantBuilder hints;
    g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&hints, "{sv}", "desktop-entry", g_variant_new_string(CURUK_APP_ID));
    g_variant_builder_add(&hints, "{sv}", "urgency", g_variant_new_byte(1));
    g_dbus_connection_call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                           "org.freedesktop.Notifications", "Notify",
                           g_variant_new("(susssasa{sv}i)", "Curuk", 0u, "curuk", n->title, n->body, NULL,
                                         &hints, -1),
                           NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL, NULL);
    return G_SOURCE_REMOVE;
}

static gpointer
shell_main(gpointer ud)
{
    (void)ud;
    g_main_context_push_thread_default(shell_ctx);
    GError *err = NULL;
    bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
    if (!bus) {
        LOG_WARN("no session bus: tray icon and notifications off (%s)", err->message);
        g_error_free(err);
    } else if (tray_wanted) {
        tray_enable();
    }
    g_main_loop_run(shell_loop);
    if (bus) {
        tray_disable();
        g_dbus_connection_flush_sync(bus, NULL, NULL);
        g_object_unref(bus);
        bus = NULL;
    }
    g_main_context_pop_thread_default(shell_ctx);
    return NULL;
}

void
xdg_shell_start(void)
{
    if (shell_thread)
        return;
    sni_info = g_dbus_node_info_new_for_xml(SNI_XML, NULL);
    menu_info = g_dbus_node_info_new_for_xml(MENU_XML, NULL);
    if (!sni_info || !menu_info)
        return;
    tray_wanted = curuk_tray_wanted();
    shell_ctx = g_main_context_new();
    shell_loop = g_main_loop_new(shell_ctx, FALSE);
    shell_thread = g_thread_new("curuk-shell", shell_main, NULL);
}

void
xdg_shell_stop(void)
{
    if (!shell_thread)
        return;
    g_main_loop_quit(shell_loop);
    g_thread_join(shell_thread);
    shell_thread = NULL;
    g_main_loop_unref(shell_loop);
    g_main_context_unref(shell_ctx);
}

void
xdg_shell_tray_show(bool show)
{
    if (!shell_thread)
        return;
    tray_wanted = show;
    g_main_context_invoke(shell_ctx, apply_tray, NULL);
}

void
xdg_shell_notify(const char *title, const char *body)
{
    if (!shell_thread)
        return;
    Note *n = g_new0(Note, 1);
    n->title = g_strdup(title);
    n->body = g_strdup(body);
    g_main_context_invoke_full(shell_ctx, G_PRIORITY_DEFAULT, send_note, n, note_free);
}

/* ── settings window (GTK 3, its own process) ──────────────────────────── */

typedef struct {
    const char *path;
    Config cfg;
    bool login_was;
    GtkWidget *window, *hotkey, *step, *apps, *tray, *notify, *login, *status;
} Form;

static void
form_fail(Form *f, const char *msg, GtkWidget *focus)
{
    char *markup = g_markup_printf_escaped("<span foreground='#c42b1c'>%s</span>", msg);
    gtk_label_set_markup(GTK_LABEL(f->status), markup);
    g_free(markup);
    gtk_widget_error_bell(f->window);
    if (focus)
        gtk_widget_grab_focus(focus);
}

static void
on_save(GtkButton *b, gpointer ud)
{
    (void)b;
    Form *f = ud;
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(f->apps));
    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(buf, &s, &e);
    char *apps = gtk_text_buffer_get_text(buf, &s, &e, FALSE);
    SettingsForm form = {
        .hotkey = gtk_entry_get_text(GTK_ENTRY(f->hotkey)),
        .scroll_step = gtk_entry_get_text(GTK_ENTRY(f->step)),
        .apps = apps,
        .tray = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(f->tray)),
        .notify = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(f->notify)),
    };
    SettingsResult r = settings_save(f->path, &f->cfg, &form, xdg_hotkey_valid);
    g_free(apps);
    if (r >= SETTINGS_BAD_HOTKEY) {
        GtkWidget *focus = r == SETTINGS_BAD_HOTKEY ? f->hotkey : r == SETTINGS_BAD_STEP ? f->step
                         : r == SETTINGS_BAD_APPS ? f->apps : NULL;
        form_fail(f, settings_message(r), focus);
        return;
    }
    bool login = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(f->login));
    if (login != f->login_was && !login_set(login, f->path)) {
        form_fail(f, "Settings saved, but autostart could not be changed.", NULL);
        return;
    }
    if (r == SETTINGS_NOT_APPLIED) {
        form_fail(f, settings_message(r), NULL);
        return;
    }
    gtk_widget_destroy(f->window);
}

static void on_cancel(GtkButton *b, gpointer ud) { (void)b; gtk_widget_destroy(((Form *)ud)->window); }
static void on_open(GtkButton *b, gpointer ud) { (void)b; open_config_file(((Form *)ud)->path); }

static gboolean
on_key(GtkWidget *w, GdkEventKey *ev, gpointer ud)
{
    (void)ud;
    if (ev->keyval == GDK_KEY_Escape) {
        gtk_widget_destroy(w);
        return TRUE;
    }
    return FALSE;
}

static GtkWidget *
row_label(GtkWidget *grid, const char *text, GtkWidget *target, int row)
{
    GtkWidget *l = gtk_label_new_with_mnemonic(text);
    gtk_label_set_mnemonic_widget(GTK_LABEL(l), target);
    gtk_widget_set_halign(l, GTK_ALIGN_END);
    gtk_widget_set_valign(l, GTK_ALIGN_BASELINE);
    gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
    return l;
}

static GtkWidget *
hint(GtkWidget *grid, const char *text, int col, int row)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
    gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_grid_attach(GTK_GRID(grid), l, col, row, 1, 1);
    return l;
}

static void
on_activate(GtkApplication *app, gpointer ud)
{
    Form *f = ud;
    if (f->window) {
        gtk_window_present(GTK_WINDOW(f->window)); /* second `curuk settings` */
        return;
    }
    f->window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(f->window), "Curuk Settings");
    gtk_window_set_icon_name(GTK_WINDOW(f->window), "curuk");
    gtk_window_set_resizable(GTK_WINDOW(f->window), FALSE);
    gtk_window_set_position(GTK_WINDOW(f->window), GTK_WIN_POS_CENTER);
    g_signal_connect(f->window, "key-press-event", G_CALLBACK(on_key), NULL);

    GtkWidget *grid = gtk_grid_new();
    gtk_container_set_border_width(GTK_CONTAINER(grid), 18);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_add(GTK_CONTAINER(f->window), grid);

    f->hotkey = gtk_entry_new();
    gtk_entry_set_max_length(GTK_ENTRY(f->hotkey), KEY_MAX - 1);
    gtk_entry_set_text(GTK_ENTRY(f->hotkey), f->cfg.kb_open);
    gtk_entry_set_placeholder_text(GTK_ENTRY(f->hotkey), "off");
    gtk_entry_set_activates_default(GTK_ENTRY(f->hotkey), TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(f->hotkey), 24);
    row_label(grid, "Open _hotkey:", f->hotkey, 0);
    gtk_grid_attach(GTK_GRID(grid), f->hotkey, 1, 0, 1, 1);
    hint(grid, "e.g. alt+; or super+shift+g; empty = off.\n"
               "On Wayland, bind `curuk panel` in the desktop's shortcut settings.", 1, 1);

    f->step = gtk_spin_button_new_with_range(1, 64, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(f->step), f->cfg.scroll_step);
    gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(f->step), TRUE);
    gtk_entry_set_activates_default(GTK_ENTRY(f->step), TRUE);
    gtk_widget_set_halign(f->step, GTK_ALIGN_START);
    row_label(grid, "_Scroll step:", f->step, 2);
    gtk_grid_attach(GTK_GRID(grid), f->step, 1, 2, 1, 1);
    hint(grid, "Lines per h/j/k/l press (1-64).", 1, 3);

    f->apps = gtk_text_view_new();
    char text[CURUK_EXCLUDED_MAX * (CURUK_APP_MAX + 1)];
    settings_apps_text(&f->cfg, text, sizeof text);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(f->apps)), text, -1);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(scroll), GTK_SHADOW_IN);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scroll, -1, 90);
    gtk_container_add(GTK_CONTAINER(scroll), f->apps);
    GtkWidget *apps_label = row_label(grid, "E_xcluded apps:", f->apps, 4);
    gtk_widget_set_valign(apps_label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), scroll, 1, 4, 1, 1);
    hint(grid, "Window class or app name, one per line.", 1, 5);

    f->tray = gtk_check_button_new_with_mnemonic("Show icon in the _tray");
    f->notify = gtk_check_button_new_with_mnemonic("Show _notifications");
    f->login = gtk_check_button_new_with_mnemonic("Start Curuk at _login");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(f->tray), f->cfg.tray);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(f->notify), f->cfg.notify);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(f->login), f->login_was);
    gtk_grid_attach(GTK_GRID(grid), f->tray, 1, 6, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), f->notify, 1, 7, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), f->login, 1, 8, 1, 1);

    f->status = gtk_label_new("");
    gtk_label_set_line_wrap(GTK_LABEL(f->status), TRUE);
    gtk_label_set_xalign(GTK_LABEL(f->status), 0);
    gtk_grid_attach(GTK_GRID(grid), f->status, 0, 9, 2, 1);

    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *open = gtk_button_new_with_mnemonic("Open _Config File");
    GtkWidget *cancel = gtk_button_new_with_mnemonic("_Cancel");
    GtkWidget *save = gtk_button_new_with_mnemonic("_Save");
    gtk_widget_set_can_default(save, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(save), "suggested-action");
    gtk_box_pack_start(GTK_BOX(buttons), open, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(buttons), save, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(buttons), cancel, FALSE, FALSE, 0);
    gtk_widget_set_margin_top(buttons, 6);
    gtk_grid_attach(GTK_GRID(grid), buttons, 0, 10, 2, 1);
    g_signal_connect(save, "clicked", G_CALLBACK(on_save), f);
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel), f);
    g_signal_connect(open, "clicked", G_CALLBACK(on_open), f);

    gtk_widget_show_all(f->window);
    gtk_widget_grab_default(save);
    gtk_widget_grab_focus(f->hotkey);
}

int
platform_settings(const char *config_path)
{
    if (!config_path) {
        fprintf(stderr, "curuk: no config path (HOME unset)\n");
        return 1;
    }
    if (!gtk_init_check(NULL, NULL))
        return curuk_settings_text(config_path);
    static Form f;
    f.path = config_path;
    config_defaults(&f.cfg);
    if (access(config_path, R_OK) == 0 && !config_load(&f.cfg, config_path))
        LOG_WARN("config %s has errors; the window shows what could be read", config_path);
    f.login_was = login_enabled();
    /* GtkApplication gives one window per session: a second run presents it. */
    /* Same id as the desktop file, so Wayland docks find its name and icon. */
    GtkApplication *app = gtk_application_new(CURUK_APP_ID, (GApplicationFlags)0);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), &f);
    int status = g_application_run(G_APPLICATION(app), 0, NULL);
    g_object_unref(app);
    return status;
}

#endif /* CURUK_WITH_GTK */
