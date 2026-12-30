#ifndef CURUK_H
#define CURUK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef CURUK_VERSION
#define CURUK_VERSION "0.3.0"
#endif

typedef struct { double x, y;       } CurukPoint;
typedef struct { double x, y, w, h; } CurukRect;

#ifdef __APPLE__
#define Point CurukPoint
#define Rect  CurukRect
#else
typedef CurukPoint Point;
typedef CurukRect  Rect;
#endif

typedef enum { MODE_IDLE = 0, MODE_PANEL } Mode;
typedef enum { MOUSE_LEFT = 0, MOUSE_RIGHT = 1, MOUSE_MIDDLE = 2 } MouseBtn;

/* Reverse-DNS id for the macOS bundle, login items and settings lock. */
#define CURUK_APP_ID "org.curuk.Curuk"

#define KEY_MAX 32
#define CURUK_APP_MAX 160
#define CURUK_EXCLUDED_MAX 8

typedef struct {
    char kb_open[KEY_MAX];
    char excluded_apps[CURUK_EXCLUDED_MAX][CURUK_APP_MAX];
    int excluded_count;
    int scroll_step;
    bool tray;   /* tray / menu bar icon when the backend has one */
    bool notify; /* desktop notifications for events that block use */
    bool broken; /* the file did not load, so excluded_apps may be incomplete */
} Config;

#define CURUK_SCREENS_MAX 16

/*
 * What the grid covers: a display or, on Wayland, the chosen output. Re-read
 * before every action; every field must match for the scope to still be valid.
 * Desktop backends fill in `excluded` only; the core knows the display.
 */
typedef struct {
    char app[CURUK_APP_MAX];
    uintptr_t identity;
    unsigned long pid;
    double x, y, w, h;
    bool excluded; /* focused app is in excluded_apps */
} CurukScope;

#define CURUK_LABEL_MAX 8

struct platform_ops {
    void (*mouse_move)(double x, double y);
    void (*mouse_position)(Point *p);
    void (*mouse_click)(MouseBtn btn, double x, double y);
    void (*mouse_dclick)(double x, double y);
    void (*mouse_scroll)(double dx, double dy);
    /* Press at (x0,y0), move to (x1,y1), release; NULL when the backend lacks
       native drag. Returns false when any native step failed; the backend
       still releases the button it pressed before returning. */
    bool (*mouse_drag)(double x0, double y0, double x1, double y1);
    void (*panel_acquire)(void);
    void (*panel_release)(void);
    void (*panel_show)(Rect screen);
    void (*panel_hide)(void);
    void (*panel_draw)(Rect screen);
    /* Start or stop calling panel_tick once per frame. A backend that sets this
       also reports releases through panel_key_up; NULL: one step per press or repeat. */
    void (*panel_animate)(bool on);
    /* What the user's layout prints on the key at US position `us`, as UTF-8.
       False or NULL op: the US character is shown. */
    bool (*key_label)(char us, char out[CURUK_LABEL_MAX]);
    bool (*panel_frontmost)(void);
    bool (*panel_scope)(CurukScope *scope);
    /* panel_scope already returns the area the grid covers (Wayland output). */
    bool scope_is_output;
    void (*run)(void);
    void (*quit)(void);
    /* Display containing `at` (nearest one if none), in panel coordinates. */
    void (*screen_bounds)(Point at, Rect *r);
    /* All displays in panel coordinates; NULL when the grid cannot change display. */
    int (*screens)(Rect *out, int max);
    /* Optional desktop shell; NULL when the backend has none. rebind swaps
       the open hotkey ("" disables it) and leaves none bound on failure. */
    bool (*rebind)(const char *keys);
    void (*notify)(const char *title, const char *body);
    void (*tray_show)(bool show);
};

extern const struct platform_ops *g_ops;
extern Config g_cfg;
extern Mode g_mode;

void platform_init(int argc, char **argv);
/* `curuk settings`: run the settings window; returns the exit status. */
int platform_settings(const char *config_path);
/* `curuk install` / `uninstall`: make Curuk findable in the OS launcher. */
int platform_install(bool install, const char *config_path);

#endif
