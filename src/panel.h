#ifndef CURUK_PANEL_H
#define CURUK_PANEL_H

#include "curuk.h"

/* Black behind the grid so labels stand out; 0x80 = 50%. Each backend supplies
   it where it costs least (compositor or buffer clear); panel_draw() does not. */
#define PANEL_SCRIM_ALPHA 0x80
#define PANEL_COLS 5
#define PANEL_ROWS 4
#define PANEL_REGIONS (PANEL_COLS * PANEL_ROWS)
/* Key positions, named by their US character (see keys.h); the labels drawn come
   from the user's layout. Row-major over the 5x4 grid; h/j/k/l are reserved for scrolling. */
#define PANEL_KEYS "qwertasdfgzxcvbnuiop"
/* All 26 letters are taken (20 labels, h/j/k/l, m, y), so drag uses the
   Tab key: no label, action, hotkey or text-editing meaning inside the grid. */
#define DRAG_KEY '\t'

typedef struct {
    int x, y, w, h;
} CurukBox;

void panel_init(void);
void panel_open(void);
/* Read the labels from the user's layout again; the caller redraws. */
void panel_load_labels(void);
void panel_close(void);
bool panel_visible(void);
CurukBox panel_region(void);
void panel_key(int key);
void panel_draw(Rect screen);
/* Bounds of everything panel_draw paints, antialiasing included, in the same
   coordinates; empty when hidden. Lets a backend clear and damage only that. */
Rect panel_extent(void);

#endif
