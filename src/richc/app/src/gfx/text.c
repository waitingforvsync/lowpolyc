// text.c
//
// Laying out text: a pen stepped through a string's codepoints, moved on by each glyph's advance
// and back to the start of a line by each newline.

#include "richc/gfx/text.h"

// How much bigger than it was built font is at size, whose 0 is the size it was built for.
static float rc_text_scale(const rc_font *font, float size)
{
    RC_ASSERT(size >= 0.0f);

    return size > 0.0f ? size / font->size : 1.0f;
}


// The character at cursor, which is not the end of text, as it is drawn: U+FFFD if it is malformed.
static rc_str_utf8_char rc_text_next(rc_str text, uint32_t cursor)
{
    rc_str_utf8_char next = rc_str_utf8_next(text, cursor);

    return (rc_str_utf8_char) {
        .codepoint = next.codepoint == RC_CODEPOINT_NONE ? RC_CODEPOINT_REPLACEMENT : next.codepoint,
        .cursor = next.cursor
    };
}


// True if codepoint is part of a line ending, which draws nothing.
static bool rc_text_is_line_break(uint32_t codepoint)
{
    return codepoint == '\n' || codepoint == '\r';
}


// Where a pen at offset goes after codepoint, which draws as glyph, at scale.
static rc_vec2f rc_text_step(const rc_font *font, rc_vec2f offset, uint32_t codepoint, uint32_t glyph, float scale)
{
    if (codepoint == '\r') {
        return offset;
    }

    if (codepoint == '\n') {
        return rc_vec2f_make(0.0f, offset.y + (font->ascent + font->descent + font->line_gap) * scale);
    }

    float advance = rc_view_font_glyph_get(font->glyphs, glyph).advance;

    return rc_vec2f_make(offset.x + advance * scale, offset.y);
}


// One of a glyph's quads, drawn where the pen is, at scale.
static rc_text_quad rc_text_quad_make(rc_font_quad quad, const rc_text_pen *pen, float scale)
{
    rc_vec2f position = rc_vec2f_add(pen->origin, pen->offset);
    rc_vec2f min = rc_vec2f_scalar_mul(rc_box2f_min(quad.box), scale);
    rc_vec2f max = rc_vec2f_scalar_mul(rc_box2f_max(quad.box), scale);

    return (rc_text_quad) {
        .box = rc_box2f_make(rc_vec2f_add(position, min), rc_vec2f_add(position, max)),
        .texels = rc_box2f_make(rc_vec2f_from_vec2i(rc_box2i_min(quad.texels)), rc_vec2f_from_vec2i(rc_box2i_max(quad.texels))),
        .color = pen->color,
        .thickening = pen->thickening
    };
}


// Append the quads that draw glyph where the pen is, at scale.
static void rc_text_append_glyph(rc_array_text_quad *quads, const rc_text_pen *pen, const rc_font *font, uint32_t glyph, float scale,
                                 rc_arena *arena)
{
    rc_view_font_quad parts = rc_font_quads(font, glyph);

    for (uint32_t i = 0; i < parts.num; i++) {
        rc_array_text_quad_push(quads, rc_text_quad_make(rc_view_font_quad_get(parts, i), pen, scale), arena);
    }
}


void rc_text_append(rc_array_text_quad *quads, rc_text_pen *pen, const rc_font *font, rc_str text, rc_arena *arena)
{
    RC_ASSERT(pen->thickening >= 0.0f && pen->thickening <= 1.0f);

    if (font->glyphs.num == 0) {
        return;
    }

    float scale = rc_text_scale(font, pen->size);
    uint32_t cursor = 0;

    while (cursor < text.len) {
        rc_str_utf8_char c = rc_text_next(text, cursor);
        uint32_t glyph = rc_font_find(font, c.codepoint);

        if (!rc_text_is_line_break(c.codepoint)) {
            rc_text_append_glyph(quads, pen, font, glyph, scale, arena);
        }

        pen->offset = rc_text_step(font, pen->offset, c.codepoint, glyph, scale);
        cursor = c.cursor;
    }
}


rc_box2f rc_text_bounds(const rc_font *font, rc_str text, float size)
{
    if (font->glyphs.num == 0) {
        return (rc_box2f) {0};
    }

    float scale = rc_text_scale(font, size);
    rc_vec2f offset = rc_vec2f_make_zero();
    float width = 0.0f;
    uint32_t cursor = 0;

    while (cursor < text.len) {
        rc_str_utf8_char c = rc_text_next(text, cursor);

        offset = rc_text_step(font, offset, c.codepoint, rc_font_find(font, c.codepoint), scale);
        width = rc_max_f32(width, offset.x);
        cursor = c.cursor;
    }

    return rc_box2f_make(rc_vec2f_make(0.0f, -font->ascent * scale), rc_vec2f_make(width, offset.y + font->descent * scale));
}
