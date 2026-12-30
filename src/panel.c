#include "panel.h"
#include "config.h"
#include "log.h"
#include "platform_draw.h"
#include "shell.h"

#include <math.h>
#include <string.h>

static struct {
    bool visible;
    CurukScope scope;
    Rect screen;
    CurukBox area;
    int ax, ay;
    CurukBox undo[PANEL_REGIONS + 2];
    int depth;
    /* Virtual drag: drag_anchored holds the start (dx,dy); no physical button
       until Return confirms and the current aim (ax,ay) is the drop point. */
    bool drag_anchored;
    int dx, dy;
    char labels[PANEL_REGIONS][CURUK_LABEL_MAX];
    int count; /* digits typed so far; multiplies the next scroll or move */
    bool moved; /* the aim was placed by hand, so a click needs no letter */
    unsigned held; /* movement keys that are down, see move_bit */
    double glide, fx, fy; /* seconds held; fractions of a point not moved yet */
} s;

/* Last click or drag, for '.'. Outlives the grid. */
static struct {
    enum { LAST_NONE, LAST_CLICK, LAST_DCLICK, LAST_DRAG } kind;
    MouseBtn btn;
    int x, y, x0, y0;
} last;

/* Bounds a typo; X11 sends one event per wheel step. */
#define COUNT_MAX 99

/* A tap moves one point; a key held longer than this glides (seconds). */
#define GLIDE_DELAY 0.2

static const uint32_t C_INK = 0xFFEEF4FA;
static const uint32_t C_ACCENT = 0xFFFFB86C;
static const uint32_t C_CELL_KEY = 0xFF263647;
static const uint32_t C_HALO = 0xAA05090E;
static const uint32_t C_ROPE = 0xFF8BE9FD;

static bool
rect_ok(Rect r)
{
    return isfinite(r.x) && isfinite(r.y) && isfinite(r.w) && isfinite(r.h) &&
        r.w >= 1 && r.h >= 1 && r.x > -1e8 && r.y > -1e8 && r.w < 1e8 && r.h < 1e8;
}

/* A point on the edge two screens share belongs to the right or lower one. */
Rect
nearest_screen(const Rect *screens, int n, Point at)
{
    int pick = 0;
    double best = -1;
    for (int i = 0; i < n; i++) {
        Rect r = screens[i];
        double x1 = r.x + r.w, y1 = r.y + r.h;
        double dx = at.x < r.x ? r.x - at.x : at.x >= x1 ? at.x - x1 + 1 : 0;
        double dy = at.y < r.y ? r.y - at.y : at.y >= y1 ? at.y - y1 + 1 : 0;
        if (best < 0 || dx * dx + dy * dy < best) {
            best = dx * dx + dy * dy;
            pick = i;
        }
    }
    return screens[pick];
}

static bool
scope_ok(const CurukScope *sc)
{
    return sc->app[0] != '\0' && sc->identity != 0 &&
        rect_ok((Rect){ sc->x, sc->y, sc->w, sc->h });
}

static void
display_scope(CurukScope *sc, Rect r)
{
    memset(sc, 0, sizeof *sc);
    memcpy(sc->app, "display", sizeof "display");
    sc->identity = sc->pid = 1;
    sc->x = r.x;
    sc->y = r.y;
    sc->w = r.w;
    sc->h = r.h;
}

/* The display containing `at`, or the output on Wayland. False over an excluded
   app. */
static bool
read_scope(CurukScope *sc, Point at)
{
    memset(sc, 0, sizeof *sc);
    if (!g_ops || !g_ops->panel_scope)
        return false;
    bool found = g_ops->panel_scope(sc);
    if (g_ops->scope_is_output)
        return found;
    if (sc->excluded)
        return false;
    Rect r = { 0, 0, 0, 0 };
    g_ops->screen_bounds(at, &r);
    display_scope(sc, r);
    return true;
}

/* Re-resolve the display (or Wayland output); false if it changed. */
static bool
scope_valid(void)
{
    CurukScope now;
    if (!read_scope(&now, (Point){ s.scope.x + s.scope.w / 2.0, s.scope.y + s.scope.h / 2.0 }))
        return false;
    if (s.scope.pid != 0 && now.pid == 0)
        return false;
    if (!scope_ok(&now) || config_is_excluded_app(&g_cfg, now.app))
        return false;
    return now.identity == s.scope.identity &&
        (now.pid == s.scope.pid || s.scope.pid == 0 || now.pid == 0) &&
        strcmp(now.app, s.scope.app) == 0 &&
        now.x == s.scope.x && now.y == s.scope.y &&
        now.w == s.scope.w && now.h == s.scope.h;
}

static int
split_start(int origin, int size, int index, int parts)
{
    return origin + (int)(((long long)size * index) / parts);
}

static CurukBox
region_box(CurukBox a, int index)
{
    int col = index % PANEL_COLS;
    int row = index / PANEL_COLS;
    int x0 = split_start(a.x, a.w, col, PANEL_COLS);
    int x1 = split_start(a.x, a.w, col + 1, PANEL_COLS);
    int y0 = split_start(a.y, a.h, row, PANEL_ROWS);
    int y1 = split_start(a.y, a.h, row + 1, PANEL_ROWS);
    return (CurukBox){ x0, y0, x1 - x0, y1 - y0 };
}

/* Case-insensitive label lookup over the 20 row-major keys. */
static int
region_index(int key)
{
    static const char keys[] = PANEL_KEYS;
    if (key >= 'A' && key <= 'Z')
        key = key - 'A' + 'a';
    if (key <= 0 || key > 127)
        return -1;
    const char *found = strchr(keys, key);
    return found ? (int)(found - keys) : -1;
}

static void
redraw(void)
{
    if (s.visible && g_ops && g_ops->panel_draw)
        g_ops->panel_draw(s.screen);
}

static void
aim_center(void)
{
    s.ax = s.area.x + s.area.w / 2;
    s.ay = s.area.y + s.area.h / 2;
    s.moved = false;
}

static int
step(void)
{
    return g_cfg.scroll_step > 0 && g_cfg.scroll_step <= 64 ? g_cfg.scroll_step : 3;
}

static bool
gliding(void)
{
    return s.held && s.glide > GLIDE_DELAY;
}

static void
glide_stop(void)
{
    if (s.held && g_ops->panel_animate)
        g_ops->panel_animate(false);
    s.held = 0;
}

static void
close_panel(void)
{
    glide_stop();
    s.visible = false;
    s.depth = 0;
    s.drag_anchored = false;
    s.dx = s.dy = 0;
    g_mode = MODE_IDLE;
    if (g_ops->panel_release)
        g_ops->panel_release();
    if (g_ops->panel_hide)
        g_ops->panel_hide();
}

void
panel_init(void)
{
    memset(&s, 0, sizeof s);
    memset(&last, 0, sizeof last);
}

bool
panel_visible(void)
{
    return s.visible;
}

CurukBox
panel_region(void)
{
    return s.area;
}

void
panel_close(void)
{
    if (s.visible)
        close_panel();
}

void
panel_load_labels(void)
{
    for (int i = 0; i < PANEL_REGIONS; i++) {
        char *label = s.labels[i];
        if (!g_ops->key_label || !g_ops->key_label(PANEL_KEYS[i], label) || !label[0]) {
            label[0] = PANEL_KEYS[i];
            label[1] = '\0';
        }
    }
}

void
panel_open(void)
{
    if (s.visible) {
        close_panel();
        return;
    }
    if (g_cfg.broken) { /* it may open over an app the user excluded */
        LOG_ERR("grid: closed until the config file is fixed and reloaded");
        curuk_notify("Curuk cannot open the grid",
                     "The config file has errors or cannot be read. Fix it, then run `curuk reload`.");
        return;
    }
    memset(&s, 0, sizeof s);
    Point cursor = { 0, 0 };
    if (g_ops->mouse_position)
        g_ops->mouse_position(&cursor);
    if (!read_scope(&s.scope, cursor) || !scope_ok(&s.scope) ||
        config_is_excluded_app(&g_cfg, s.scope.app)) {
        LOG_DEBUG("grid: excluded app or no usable display");
        return;
    }
    g_ops->screen_bounds((Point){ s.scope.x + s.scope.w / 2.0, s.scope.y + s.scope.h / 2.0 }, &s.screen);
    if (!rect_ok(s.screen)) {
        LOG_WARN("grid: no usable screen bounds");
        return;
    }
    /* Scope clipped to the display. The initial aim is the cursor when it sits
       inside, else the centre; scrolling never moves the aim. */
    CurukBox base = { (int)s.screen.x, (int)s.screen.y, (int)s.screen.w, (int)s.screen.h };
    double wl = s.scope.x > base.x ? s.scope.x : base.x;
    double wt = s.scope.y > base.y ? s.scope.y : base.y;
    double wr = s.scope.x + s.scope.w < base.x + base.w ? s.scope.x + s.scope.w : base.x + base.w;
    double wb = s.scope.y + s.scope.h < base.y + base.h ? s.scope.y + s.scope.h : base.y + base.h;
    int win_w = (int)(wr - wl), win_h = (int)(wb - wt);
    CurukBox root = win_w >= 2 && win_h >= 2
        ? (CurukBox){ (int)wl, (int)wt, win_w, win_h }
        : base;
    s.area = root;
    aim_center();
    if (g_ops->mouse_position) {
        int cx = (int)floor(cursor.x), cy = (int)floor(cursor.y);
        if (cx >= root.x && cy >= root.y &&
            cx < root.x + root.w && cy < root.y + root.h) {
            s.ax = cx;
            s.ay = cy;
        }
    }
    panel_load_labels();
    s.visible = true;
    g_mode = MODE_PANEL;
    if (g_ops->panel_acquire)
        g_ops->panel_acquire();
    if (!s.visible)
        return;
    if (g_ops->panel_show)
        g_ops->panel_show(s.screen);
    LOG_DEBUG("grid opened");
    redraw();
}

static void
act_scroll(double dx, double dy)
{
    if (!scope_valid()) {
        close_panel();
        return;
    }
    if (!g_ops->mouse_move || !g_ops->mouse_scroll) {
        LOG_WARN("grid: scroll is unavailable on this backend");
        return;
    }
    g_ops->mouse_move(s.ax, s.ay);
    g_ops->mouse_scroll(dx, dy);
}

static void
send_click(MouseBtn btn, bool dclick, int x, int y)
{
    if (dclick && g_ops->mouse_dclick)
        g_ops->mouse_dclick(x, y);
    else if (!dclick && g_ops->mouse_click)
        g_ops->mouse_click(btn, x, y);
}

static void
send_drag(int x0, int y0, int x1, int y1)
{
    if (!g_ops->mouse_drag(x0, y0, x1, y1))
        LOG_WARN("grid: drag did not complete cleanly");
}

/* Click the aim; false when the scope was lost and the grid closed instead. */
static bool
act_click(MouseBtn btn, bool dclick)
{
    if (!scope_valid()) {
        close_panel();
        return false;
    }
    send_click(btn, dclick, s.ax, s.ay);
    last.kind = dclick ? LAST_DCLICK : LAST_CLICK;
    last.btn = btn;
    last.x = s.ax;
    last.y = s.ay;
    return true;
}

static void
act_confirm(MouseBtn btn, bool dclick)
{
    if (act_click(btn, dclick))
        close_panel();
}

/* Is the point still on a display the grid can reach? */
static bool
on_screen(int x, int y)
{
    Rect r = s.screen;
    if (!g_ops->scope_is_output)
        g_ops->screen_bounds((Point){ x, y }, &r);
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

static void
act_repeat(void)
{
    if (last.kind == LAST_NONE)
        return;
    if (scope_valid() && on_screen(last.x, last.y) &&
        (last.kind != LAST_DRAG || on_screen(last.x0, last.y0))) {
        if (last.kind == LAST_DRAG && g_ops->mouse_drag)
            send_drag(last.x0, last.y0, last.x, last.y);
        else if (last.kind != LAST_DRAG)
            send_click(last.btn, last.kind == LAST_DCLICK, last.x, last.y);
    }
    close_panel();
}

/* Restart the grid on the next display. A drag anchor survives, so a drag can
   end on another display. */
static bool
next_screen(void)
{
    Rect all[CURUK_SCREENS_MAX];
    int n = g_ops->screens ? g_ops->screens(all, CURUK_SCREENS_MAX) : 0;
    if (n < 2)
        return false;
    int next = 0;
    for (int i = 0; i < n; i++)
        if (all[i].x == s.screen.x && all[i].y == s.screen.y)
            next = (i + 1) % n;
    if (!rect_ok(all[next]))
        return false;
    s.screen = all[next];
    display_scope(&s.scope, s.screen);
    s.area = (CurukBox){ (int)s.screen.x, (int)s.screen.y, (int)s.screen.w, (int)s.screen.h };
    s.depth = 0;
    aim_center();
    if (g_ops->panel_show)
        g_ops->panel_show(s.screen);
    return true;
}

/* One bit per movement key: up, down, left, right for the arrows, then the same
   for k j h l, so that letting go of one of a pair keeps the other. */
static unsigned
move_bit(int key)
{
    if (key >= KEY_UP && key <= KEY_RIGHT)
        return 1u << (key - KEY_UP);
    switch (key) {
    case 'k': case 'K': return 1u << 4;
    case 'j': case 'J': return 1u << 5;
    case 'h': case 'H': return 1u << 6;
    case 'l': case 'L': return 1u << 7;
    }
    return 0;
}

static void
move_dir(unsigned bits, int *dx, int *dy)
{
    bits |= bits >> 4;
    *dy = !!(bits & 2) - !!(bits & 1);
    *dx = !!(bits & 8) - !!(bits & 4);
}

static CurukBox
whole_grid(void)
{
    return s.depth > 0 ? s.undo[0] : s.area;
}

/* Move the aim and the pointer, clamped to the whole grid. Leaving the chosen
   cell returns to the whole grid. */
static bool
move_aim(int dx, int dy)
{
    CurukBox g = whole_grid();
    int right = g.x + g.w - 1, bottom = g.y + g.h - 1;
    int nx = s.ax + dx, ny = s.ay + dy;
    nx = nx < g.x ? g.x : nx > right ? right : nx;
    ny = ny < g.y ? g.y : ny > bottom ? bottom : ny;
    if (nx == s.ax && ny == s.ay)
        return false;
    s.ax = nx;
    s.ay = ny;
    s.moved = true;
    if (nx < s.area.x || ny < s.area.y || nx >= s.area.x + s.area.w || ny >= s.area.y + s.area.h) {
        s.area = g;
        s.depth = 0;
    }
    if (g_ops->mouse_move)
        g_ops->mouse_move(nx, ny);
    return true;
}

static bool
move_press(int key, int n)
{
    unsigned bit = move_bit(key);
    if (g_ops->panel_animate && (s.held & bit))
        return false; /* key repeat; panel_tick does the moving */
    if (!scope_valid()) {
        close_panel();
        return false;
    }
    if (g_ops->panel_animate) {
        if (!s.held) {
            s.glide = s.fx = s.fy = 0;
            g_ops->panel_animate(true);
        }
        s.held |= bit;
    }
    int dx, dy;
    move_dir(bit, &dx, &dy);
    return move_aim(dx * n, dy * n);
}

static bool
select_region(int key)
{
    int index = region_index(key);
    if (index < 0)
        return false;
    CurukBox next = region_box(s.area, index);
    /* Stop subdividing once the next cell is empty, unchanged (same origin, no
       useful subdivision) or would overflow undo. */
    if (next.w < 1 || next.h < 1 || s.depth > PANEL_REGIONS ||
        (next.w == s.area.w && next.h == s.area.h))
        return false;
    s.undo[s.depth++] = s.area;
    s.area = next;
    aim_center();
    return true;
}

static void
grid_reset(void)
{
    if (s.depth > 0)
        s.area = s.undo[0];
    s.depth = 0;
    s.moved = false;
}

/* Shift and a movement key: scroll that way (dx>0 right, dy>0 down). */
static bool
scroll_press(int key, int n)
{
    bool was = gliding();
    glide_stop();
    int dx, dy;
    move_dir(move_bit(key), &dx, &dy);
    if (!s.drag_anchored)
        act_scroll((double)dx * step() * n, (double)dy * step() * n);
    return was;
}

/* One grid key; true when the grid must redraw. */
static bool
grid_key(int key)
{
    bool shift = key & KEY_SHIFT;
    key &= ~KEY_SHIFT;
    int low = key >= 'A' && key <= 'Z' ? key | 0x20 : key;
    bool enter = key == '\r' || key == '\n';
    if (key == 27) {
        close_panel();
        return false;
    }
    if (key >= '0' && key <= '9') {
        s.count = s.count * 10 + key - '0';
        if (s.count > COUNT_MAX)
            s.count = COUNT_MAX;
        return false;
    }
    int n = s.count ? s.count : 1;
    s.count = 0;
    if (key == ' ')
        return next_screen();
    if (move_bit(key))
        return shift ? scroll_press(key, n) : move_press(key, n);
    if (key == 127 || key == 8) {
        if (s.depth <= 0)
            return false;
        s.area = s.undo[--s.depth];
        aim_center();
        return true;
    }
    if (s.drag_anchored) {
        if (!enter)
            return select_region(key);
        if (scope_valid()) {
            send_drag(s.dx, s.dy, s.ax, s.ay);
            last.kind = LAST_DRAG;
            last.x0 = s.dx;
            last.y0 = s.dy;
            last.x = s.ax;
            last.y = s.ay;
        }
        close_panel();
        return false;
    }
    if (key == KEY_PAGE_UP) { act_scroll(0, -(double)step() * n); return false; }
    if (key == KEY_PAGE_DOWN) { act_scroll(0, (double)step() * n); return false; }
    /* Keys below are excluded from PANEL_KEYS. Clicks need a letter or a move
       first; '.' does not, it reuses the last point. */
    if (key == '.') { act_repeat(); return false; }
    if (enter || low == 'm' || low == 'y' || key == ';' || key == DRAG_KEY) {
        if (s.depth <= 0 && !s.moved)
            return false;
        if (enter || low == 'm' || low == 'y') {
            act_confirm(low == 'm' ? MOUSE_RIGHT : MOUSE_LEFT, low == 'y');
            return false;
        }
        if (key == ';') { /* click, then start over with the grid still open */
            if (!act_click(MOUSE_LEFT, false))
                return false;
            grid_reset();
            if (g_ops->panel_acquire) /* the click may have cost GNOME and KDE the overlay */
                g_ops->panel_acquire();
            return true;
        }
        if (!scope_valid()) {
            close_panel();
            return false;
        }
        if (!g_ops->mouse_drag) {
            LOG_WARN("grid: drag is unavailable on this backend");
            return false;
        }
        /* Anchor the start; the full grid returns to pick the drop point. */
        s.drag_anchored = true;
        s.dx = s.ax;
        s.dy = s.ay;
        grid_reset();
        aim_center();
        return true;
    }
    return select_region(key);
}

void
panel_key(int key)
{
    if (!s.visible)
        return;
    if (g_ops->panel_frontmost && !g_ops->panel_frontmost())
        return;
    if (grid_key(key) && s.visible)
        redraw();
}

void
panel_key_up(int key)
{
    unsigned bit = key ? move_bit(key) : s.held;
    if (!(s.held & bit))
        return;
    bool was = gliding();
    if (s.held != bit) {
        s.held &= ~bit;
        return;
    }
    glide_stop();
    if (was)
        redraw(); /* the labels come back */
}

/* Speed is in grid lengths per second, so crossing any display takes about
   1.5 s: slow enough at first to place, then quadratic. */
void
panel_tick(double dt)
{
    if (!s.held || !(dt > 0))
        return;
    if (g_ops->panel_frontmost && !g_ops->panel_frontmost()) {
        glide_stop();
        return;
    }
    if (dt > 0.05)
        dt = 0.05; /* after a stall, do not jump */
    bool was = gliding();
    s.glide += dt;
    if (!gliding())
        return;
    double t = s.glide - GLIDE_DELAY;
    double speed = 0.05 + 1.5 * t * t;
    if (speed > 2.5)
        speed = 2.5;
    CurukBox g = whole_grid();
    int dx, dy;
    move_dir(s.held, &dx, &dy);
    double d = speed * (g.w > g.h ? g.w : g.h) * dt * (dx && dy ? 0.7071 : 1);
    s.fx += dx * d;
    s.fy += dy * d;
    int mx = (int)s.fx, my = (int)s.fy;
    s.fx -= mx;
    s.fy -= my;
    if (move_aim(mx, my) || !was)
        redraw();
}

static void
draw_cross(int x, int y, int half, int gap)
{
    double u = platform_draw_scale();
    int t = (int)(u + 0.5);
    half = (int)(half * u + 0.5);
    gap = (int)(gap * u + 0.5);
    platform_draw_rect((Rect){ x - gap, y - gap, 2 * gap + 1, 2 * gap + 1 }, C_HALO, 3 * u);
    platform_draw_fill_rect((Rect){ x - half, y - t / 2, 2 * half + 1, t }, C_ACCENT);
    platform_draw_fill_rect((Rect){ x - t / 2, y - half, t, 2 * half + 1 }, C_ACCENT);
    platform_draw_rect((Rect){ x - gap, y - gap, 2 * gap + 1, 2 * gap + 1 }, C_ACCENT, u);
}

/* Virtual drag endpoint: a cyan ring; nothing is pressed until confirm. */
static void
draw_anchor(int x, int y, int half)
{
    double u = platform_draw_scale();
    half = (int)(half * u + 0.5);
    platform_draw_rect((Rect){ x - half, y - half, 2 * half + 1, 2 * half + 1 }, C_HALO, 5 * u);
    platform_draw_rect((Rect){ x - half, y - half, 2 * half + 1, 2 * half + 1 }, C_ROPE, 2 * u);
}

/* Label size for region a, shared by panel_draw and panel_extent. */
static double
label_size(CurukBox a, double u, double *tw, double *th)
{
    double cw = (double)a.w / PANEL_COLS;
    double ch = (double)a.h / PANEL_ROWS;
    double fs = (cw < ch ? cw : ch) * 0.42;
    if (fs < 9 * u) fs = 9 * u;
    if (fs > 20 * u) fs = 20 * u;
    *tw = fs * 0.61 + 12 * u;
    *th = fs + 6 * u;
    return fs;
}

Rect
panel_extent(void)
{
    if (!s.visible)
        return (Rect){ 0, 0, 0, 0 };
    double u = platform_draw_scale();
    double pad = 2 * u + 2; /* 2u border stroke plus antialiasing */
    Rect r = { s.area.x - pad, s.area.y - pad, s.area.w + 2 * pad, s.area.h + 2 * pad };
    if (gliding()) {
        r = (Rect){ s.ax, s.ay, 1, 1 }; /* only the marks below */
    } else if (s.area.w > 1 || s.area.h > 1) {
        /* Labels on zoomed cells are wider than the cell and overhang the region. */
        double tw, th;
        label_size(s.area, u, &tw, &th);
        for (int i = 0; i < PANEL_REGIONS; i++) {
            CurukBox c = region_box(s.area, i);
            if (c.w >= 6 && c.h >= 6)
                r = rect_union(r, (Rect){ c.x + (c.w - tw) / 2.0 - 2, c.y + (c.h - th) / 2.0 - 2,
                                          tw + 4, th + 4 });
        }
    }
    /* Largest mark is the drag ring: half 14u plus half its 5u halo, rounded up. */
    double m = 17 * u + 2;
    r = rect_union(r, (Rect){ s.ax - m, s.ay - m, 2 * m + 1, 2 * m + 1 });
    if (s.drag_anchored)
        r = rect_union(r, (Rect){ s.dx - m, s.dy - m, 2 * m + 1, 2 * m + 1 });
    return r;
}

void
panel_draw(Rect screen)
{
    if (!s.visible)
        return;
    int sx = (int)screen.x, sy = (int)screen.y;
    CurukBox a = s.area;

    double u = platform_draw_scale();
    /* Cell lines, while cells are clearly larger than their labels. */
    double tw0, th0;
    label_size(a, u, &tw0, &th0);
    bool cells = !gliding(); /* only the crosshair while it glides */
    if (cells && a.w >= 2 * tw0 * PANEL_COLS && a.h >= 1.5 * th0 * PANEL_ROWS) {
        int t = (int)(u + 0.5);
        for (int i = 1; i < PANEL_COLS; i++)
            platform_draw_fill_rect((Rect){ split_start(a.x, a.w, i, PANEL_COLS), a.y, t, a.h }, C_ACCENT);
        for (int i = 1; i < PANEL_ROWS; i++)
            platform_draw_fill_rect((Rect){ a.x, split_start(a.y, a.h, i, PANEL_ROWS), a.w, t }, C_ACCENT);
    }
    if (cells)
        platform_draw_rect((Rect){ a.x, a.y, a.w, a.h }, C_ACCENT, 2 * u);
    if (cells && (s.area.w > 1 || s.area.h > 1)) {
        double tw, th;
        double fs = label_size(a, u, &tw, &th);
        for (int i = 0; i < PANEL_REGIONS; i++) {
            CurukBox c = region_box(a, i);
            if (c.w < 6 || c.h < 6)
                continue;
            double kx = c.x + (c.w - tw) / 2.0;
            double ky = c.y + (c.h - th) / 2.0;
            if (kx < sx || ky < sy)
                continue;
            platform_draw_fill_rect((Rect){ kx, ky, tw, th }, C_CELL_KEY);
            platform_draw_text(kx + (tw - fs * 0.61) / 2.0, ky + fs, s.labels[i], C_INK, fs);
        }
    }
    draw_cross(s.ax, s.ay, 9, 3);
    if (s.drag_anchored) {
        draw_anchor(s.dx, s.dy, 11);
        draw_anchor(s.ax, s.ay, 14);
    }
}
