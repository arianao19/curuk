/*
 * platform_draw.h - drawing primitives delegated to the active platform
 *
 * panel.c calls these during a draw pass.
 * The active backend registers implementations via platform_draw_set().
 * Coordinates are in screen points, origin top-left.
 *
 * Colors are packed ARGB: 0xAARRGGBB.
 */
#ifndef PLATFORM_DRAW_H
#define PLATFORM_DRAW_H

#include "curuk.h"

/* Smallest rect holding both; an empty (w or h <= 0) operand is ignored. */
static inline Rect
rect_union(Rect a, Rect b)
{
    if (a.w <= 0 || a.h <= 0) return b;
    if (b.w <= 0 || b.h <= 0) return a;
    double x0 = a.x < b.x ? a.x : b.x, y0 = a.y < b.y ? a.y : b.y;
    double x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    double y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return (Rect){ x0, y0, x1 - x0, y1 - y0 };
}

typedef void (*platform_draw_fill_rect_fn)(Rect r, uint32_t color_argb);
typedef void (*platform_draw_rect_fn)(Rect r, uint32_t color_argb, double line_width);
typedef void (*platform_draw_text_fn)(double x, double y, const char *text,
                                      uint32_t color_argb, double font_size);

void platform_draw_set(platform_draw_fill_rect_fn fill_rect,
                       platform_draw_rect_fn rect,
                       platform_draw_text_fn text);

/* Fill a solid rectangle. */
void platform_draw_fill_rect(Rect r, uint32_t color_argb);

/* Stroke a rectangle outline. */
void platform_draw_rect(Rect r, uint32_t color_argb, double line_width);

/* Draw text at (x, y) baseline in the given font size. */
void platform_draw_text(double x, double y, const char *text,
                        uint32_t color_argb, double font_size);

/* Device pixels per design pixel for backends whose coordinates are physical
   pixels (X11 Xft.dpi, Windows per-monitor DPI). Points/logical backends keep 1. */
void platform_draw_set_scale(double scale);
double platform_draw_scale(void);

#endif /* PLATFORM_DRAW_H */
