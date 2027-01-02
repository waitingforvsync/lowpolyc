// font/font.h
//
// Fonts for drawing text: every glyph a program needs, rasterised once from a TrueType font as a
// signed distance field into one R8 image, the atlas, with tables saying where each character's
// glyphs are in it.
//
// rc_font_make builds the lot in one call, from the font's bytes and a desc naming the size and the
// codepoints wanted. Nothing is added later: a codepoint not asked for, or not in the font, draws
// as the font's .notdef glyph, which is always built. So does one whose glyph is malformed, and if
// .notdef is malformed too, it moves the pen on but draws nothing.
//
// Everything is in texels, and a texel of the atlas is a pixel at the size the font was built for,
// with y down. A pen sits on the baseline. Each of a glyph's quads is a box relative to the pen,
// drawn from a rectangle of the atlas, and the glyph's advance then moves the pen on. Nothing is
// snapped to whole texels. To draw at another size, scale by the drawn size over the built size.
//
// A texel holds 127.5 + 127.5 d / spread, where d is its distance from the outline, positive
// inside, so the shader gets the distance back as (2 v - 1) spread from the value v it samples.
//
// A composite glyph, such as e with an acute accent, is a quad for each simple glyph it is made
// of, reusing that glyph's rectangle where it is only moved. One that is scaled, turned or
// mirrored gets a rectangle of its own.
//
// The tables are three views, whose entries hold indices rather than views of their own. Each
// entry runs to where the next one starts, and a sentinel comes last, so a run of codepoints maps
// to the glyphs up to the next run's first, and a glyph has the quads up to the next glyph's first.

#ifndef RC_FONT_FONT_H_
#define RC_FONT_FONT_H_

#include "richc/image/image.h"
#include "richc/math/box2f.h"

enum {
    RC_FONT_DEFAULT_SIZE = 32,       // pixels per em, enough for sharp text at this size and below
    RC_FONT_DEFAULT_GAP = 2,         // texels between rectangles of the atlas
    RC_FONT_MAX_SIZE = 8192,         // pixels per em
    RC_FONT_MAX_ATLAS_SIZE = 4096,   // texels on each side, the most a texture in gfx can have
    RC_FONT_END_CODEPOINT = 0x110000 // one past the last of Unicode's
};

// ---- codepoints ----

// The Unicode codepoints from first to last, both included.
typedef struct rc_codepoint_range {
    uint32_t first;
    uint32_t last;
} rc_codepoint_range;

#define RC_ARRAY_TYPE rc_codepoint_range
#define RC_ARRAY_NAME codepoint_range
#include "richc/array.template.h"

// The characters of a few encodings, as initialisers of ranges for an array, so that they combine:
// {RC_CODEPOINTS_LATIN_1, {0x2018, 0x201d}}. Each is the printable characters only, as Unicode
// numbers them, so Latin-9's euro sign is U+20AC, not its own byte 0xA4.
#define RC_CODEPOINTS_ASCII \
    {0x20, 0x7e}

#define RC_CODEPOINTS_LATIN_1 \
    RC_CODEPOINTS_ASCII, \
    {0xa0, 0xff}

#define RC_CODEPOINTS_LATIN_9 \
    RC_CODEPOINTS_ASCII, \
    {0xa0, 0xa3}, {0xa5, 0xa5}, {0xa7, 0xa7}, {0xa9, 0xb3}, {0xb5, 0xb7}, {0xb9, 0xbb}, {0xbf, 0xff}, \
    {0x152, 0x153}, {0x160, 0x161}, {0x178, 0x178}, {0x17d, 0x17e}, {0x20ac, 0x20ac}

#define RC_CODEPOINTS_WINDOWS_1252 \
    RC_CODEPOINTS_LATIN_1, \
    {0x152, 0x153}, {0x160, 0x161}, {0x178, 0x178}, {0x17d, 0x17e}, {0x192, 0x192}, {0x2c6, 0x2c6}, \
    {0x2dc, 0x2dc}, {0x2013, 0x2014}, {0x2018, 0x201a}, {0x201c, 0x201e}, {0x2020, 0x2022}, \
    {0x2026, 0x2026}, {0x2030, 0x2030}, {0x2039, 0x203a}, {0x20ac, 0x20ac}, {0x2122, 0x2122}

// ---- the font ----

// Codepoints from first_codepoint on, each with its own glyph from first_glyph on, as many as the
// next run's first glyph is ahead.
typedef struct rc_font_run {
    uint32_t first_codepoint;
    uint32_t first_glyph;
} rc_font_run;

#define RC_ARRAY_TYPE rc_font_run
#define RC_ARRAY_NAME font_run
#include "richc/array.template.h"

// How far a glyph moves the pen on, and its quads, from first_quad to the next glyph's first.
typedef struct rc_font_glyph {
    float advance;
    uint32_t first_quad;
} rc_font_glyph;

#define RC_ARRAY_TYPE rc_font_glyph
#define RC_ARRAY_NAME font_glyph
#include "richc/array.template.h"

// A box to draw, relative to the pen, and the rectangle of the atlas to draw in it, the same size.
typedef struct rc_font_quad {
    rc_box2f box;
    rc_box2i texels;
} rc_font_quad;

#define RC_ARRAY_TYPE rc_font_quad
#define RC_ARRAY_NAME font_quad
#include "richc/array.template.h"

// A font's tables and metrics, in texels.
typedef struct rc_font {
    rc_view_font_run runs;       // by first codepoint, then a sentinel at RC_FONT_END_CODEPOINT
    rc_view_font_glyph glyphs;   // .notdef first, then a sentinel
    rc_view_font_quad quads;
    float size;                  // pixels per em
    float spread;                // how far either side of the outline the field reaches
    float ascent;                // from the baseline up to the top of a line
    float descent;               // from the baseline down to the bottom of a line
    float line_gap;              // between one line's bottom and the next one's top
    rc_vec2i atlas_size;
} rc_font;

// ---- building ----

// What to build. Zero fields mean the defaults.
typedef struct rc_font_desc {
    float size;                           // pixels per em; 0 is RC_FONT_DEFAULT_SIZE
    rc_view_codepoint_range codepoints;   // in any order, overlapping as they like; none is ASCII
    rc_vec2i atlas_size;                  // {0} is the smallest that fits
    int32_t gap;                          // texels between rectangles; 0 is RC_FONT_DEFAULT_GAP
} rc_font_desc;

typedef enum rc_font_error {
    RC_FONT_ERROR_NONE = 0,
    RC_FONT_ERROR_NOT_TRUETYPE,   // not an sfnt with glyf outlines: a CFF font or a collection, say
    RC_FONT_ERROR_TRUNCATED,      // the font's tables run past the end of its data
    RC_FONT_ERROR_BAD_TABLE,      // a table every font needs is missing or malformed
    RC_FONT_ERROR_NO_UNICODE,     // the font maps no Unicode codepoints to glyphs
    RC_FONT_ERROR_TOO_BIG         // the glyphs don't fit the atlas size asked for, or any
} rc_font_error;

typedef struct rc_font_result {
    rc_font font;                 // {0} on any error
    rc_image atlas;               // R8; {0} on any error
    rc_arena_mark atlas_mark;     // where the atlas starts in the arena; {0} on any error
    uint8_t error;                // rc_font_error
} rc_font_result;

// Build the font desc asks for from font_data, a TrueType font, which is only read during the call.
// The tables go in arena, then the atlas, last, so that once it is uploaded, restoring arena to
// atlas_mark drops the atlas and keeps the font. On an error, arena is left as it was.
rc_font_result rc_font_make(rc_view_bytes font_data, const rc_font_desc *desc, rc_arena *arena, rc_arena scratch);

// ---- reading ----

// The glyph codepoint draws as, or 0, .notdef, if the font has none for it.
uint32_t rc_font_find(const rc_font *font, uint32_t codepoint);

// The quads glyph draws, which a font of {0} has none of.
rc_view_font_quad rc_font_quads(const rc_font *font, uint32_t glyph);

#endif // RC_FONT_FONT_H_
