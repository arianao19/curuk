#ifndef CURUK_LABEL_FONT_H
#define CURUK_LABEL_FONT_H

#include <cairo.h>
#include <stdbool.h>

/* Cairo's text API never tries a second font, so a letter missing from
   Monospace would show as an empty box. */
static inline bool
label_font_has(const char *text)
{
    cairo_matrix_t size, identity;
    cairo_matrix_init_scale(&size, 16, 16);
    cairo_matrix_init_identity(&identity);
    cairo_font_options_t *options = cairo_font_options_create();
    cairo_font_face_t *face = cairo_toy_font_face_create("Monospace",
        CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_scaled_font_t *font = cairo_scaled_font_create(face, &size, &identity, options);
    cairo_glyph_t *glyphs = NULL;
    int count = 0;
    bool ok = cairo_scaled_font_text_to_glyphs(font, 0, 0, text, -1, &glyphs, &count,
        NULL, NULL, NULL) == CAIRO_STATUS_SUCCESS && count > 0;
    for (int i = 0; ok && i < count; i++)
        ok = glyphs[i].index != 0;
    cairo_glyph_free(glyphs);
    cairo_scaled_font_destroy(font);
    cairo_font_face_destroy(face);
    cairo_font_options_destroy(options);
    return ok;
}

#endif
