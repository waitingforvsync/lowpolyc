// gfx/text.h
//
// Drawing text with an rc_font. First it is laid out, on the CPU: a pen moves along the baseline
// and down the lines, appending a quad for each part of each glyph to an array. Then a renderer,
// which holds the font's atlas on the GPU, draws all the quads at once.
//
//   // Once
//   rc_font_desc desc = {0};
//   rc_font_result built = rc_font_make(rc_font_roboto(), &desc, &arena, scratch);
//   rc_font font = built.font;
//   rc_text_renderer renderer = rc_text_renderer_make(&font, built.atlas, view_format);
//
//   // Each frame
//   rc_array_text_quad quads = rc_array_text_quad_make(1000, &frame);
//   rc_text_pen pen = {.origin = {20, 40}, .size = 24, .color = white};
//
//   rc_text_append(&quads, &pen, &font, RC_STR("Some of this is "), &frame);
//   pen.color = red;
//   rc_text_append(&quads, &pen, &font, RC_STR("red\nand so is this line"), &frame);
//   rc_text_renderer_draw(&renderer, pass, quads.view, size);
//
// Positions are in pixels, y down, from the top left of what is drawn to. They are never snapped
// to whole ones, so text can be at any position and of any size.
//
// A glyph's edges are found from its distance field for the size it is drawn, so one font does for
// many sizes. Build it at 32 pixels per em, the default, or at the biggest size it will be drawn
// if that is more: smaller, it loses little, but much bigger, its corners are seen to be rounded.
//
// Text blends in linear light, as everything should, but small text is nearly all edges, and a
// pixel giving half the light of white looks much nearer white than black. So dark text on light
// looks thin, and a pen's thickening makes up for it.

#ifndef RC_GFX_TEXT_H_
#define RC_GFX_TEXT_H_

#include "richc/font/font.h"
#include "richc/gfx/gfx.h"

// ---- layout ----

// Part of a glyph, ready to draw: a box in pixels, and the rectangle of the atlas to draw in it.
typedef struct rc_text_quad {
    rc_box2f box;
    rc_box2f texels;
    rc_gfx_color color;
    float thickening;
} rc_text_quad;

#define RC_ARRAY_TYPE rc_text_quad
#define RC_ARRAY_NAME text_quad
#include "richc/array.template.h"

// What writes text, and where it has got to. Make one with an origin, a size and a colour, and
// appending text moves it on, so that what is appended next carries on from there. Its size,
// colour and thickening can be changed in between.
typedef struct rc_text_pen {
    rc_vec2f origin;      // where the first line's baseline starts; the other lines start below it
    rc_vec2f offset;      // how far the pen is from the origin, on the baseline of its line
    float size;           // pixels per em, never negative; 0 is the size the font was built for
    rc_gfx_color color;   // linear, and not multiplied by its alpha; {0} can't be seen
    float thickening;     // from 0, none, to 1, which suits black on white: see above
} rc_text_pen;

// Append the quads that draw text, which is UTF-8, in font, and move the pen past it. A newline
// takes the pen to the start of the next line, down by the font's ascent, descent and line gap at
// the pen's size then, so set the size of bigger text before the newline that leads to it. A
// carriage return does nothing. Any other character, a tab included, draws as the font's glyph for
// it, or as .notdef if it has none. Malformed UTF-8 draws as U+FFFD, the replacement character,
// would, so as .notdef unless the font was built with it. A font of {0} draws nothing, and leaves
// the pen where it is.
void rc_text_append(rc_array_text_quad *quads, rc_text_pen *pen, const rc_font *font, rc_str text, rc_arena *arena);

// The box text's lines fill at size (0: the font's own), relative to the origin of a pen that
// starts with it: as wide as its widest line, and from the first line's ascent to the last one's
// descent. Widths are how far the pen moves, so spaces at a line's end count. A newline always
// starts another line, even at the end, and no text at all is one line of no width. A few glyphs
// may reach outside the box. A font of {0} has a box of {0}.
rc_box2f rc_text_bounds(const rc_font *font, rc_str text, float size);

// ---- drawing ----

// What draws text in one font: its atlas on the GPU, and a pipeline for one format. Made by
// rc_text_renderer_make; its fields are not for use.
typedef struct rc_text_renderer {
    rc_gfx_render_pipeline pipeline_;
    rc_gfx_sampler sampler_;
    rc_gfx_texture atlas_;
    rc_gfx_buffer uniforms_;
    rc_gfx_bind_group bind_group_;
    rc_gfx_buffer quads_;
    uint32_t capacity_;   // how many quads the buffer holds; it grows as it needs to
} rc_text_renderer;

// Make a renderer for the font and atlas that rc_font_make built, drawing to views of format, an
// rc_gfx_texture_format. That should be an sRGB one, or colours come out too dark and edges blend
// wrongly. The atlas is copied to the GPU, so it may be dropped after this.
rc_text_renderer rc_text_renderer_make(const rc_font *font, rc_image atlas, uint8_t format);

// Destroy the renderer's GPU objects, after the last submit that uses them, and zero it.
void rc_text_renderer_release(rc_text_renderer *renderer);

// Draw quads over what is there, later ones over earlier. They must all have been laid out with the
// renderer's font, as another's would draw as scraps of the wrong glyphs: with two fonts, keep an
// array and a renderer for each. pass must have one colour attachment, of the renderer's format,
// and no depth. size is how much of the quads' space it shows, which is its size in pixels if they
// were laid out in pixels. It should have the same proportions, or the text is stretched.
//
// A renderer has one buffer for its quads, so once it has drawn, submit that before drawing with it
// again (asserted): put all the text in its font in one array. Drawing replaces the pass's
// pipeline, bind group 0 and vertex buffer 0, unless there are no quads, when it does nothing.
void rc_text_renderer_draw(rc_text_renderer *renderer, rc_gfx_render_pass pass, rc_view_text_quad quads, rc_vec2i size);

#endif // RC_GFX_TEXT_H_
