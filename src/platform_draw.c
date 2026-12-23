#include "platform_draw.h"

static platform_draw_fill_rect_fn s_fill_rect;
static platform_draw_rect_fn s_rect;
static platform_draw_text_fn s_text;
static double s_scale = 1.0;

void
platform_draw_set_scale(double scale)
{
    s_scale = scale >= 0.5 && scale <= 8.0 ? scale : 1.0;
}

double
platform_draw_scale(void)
{
    return s_scale;
}

void
platform_draw_set(platform_draw_fill_rect_fn fill_rect,
                  platform_draw_rect_fn rect,
                  platform_draw_text_fn text)
{
    s_fill_rect = fill_rect;
    s_rect = rect;
    s_text = text;
}

void
platform_draw_fill_rect(Rect r, uint32_t color_argb)
{
    if (s_fill_rect)
        s_fill_rect(r, color_argb);
}

void
platform_draw_rect(Rect r, uint32_t color_argb, double line_width)
{
    if (s_rect)
        s_rect(r, color_argb, line_width);
}

void
platform_draw_text(double x, double y, const char *text,
                   uint32_t color_argb, double font_size)
{
    if (s_text)
        s_text(x, y, text, color_argb, font_size);
}
