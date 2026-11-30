// font/ttf.h
//
// Private to the font code: reading TrueType fonts, the sfnt files with glyf outlines.
//
// rc_ttf_parse checks the table directory and the tables every font needs, and keeps views of
// them, so it allocates nothing and the font's bytes must outlive what it returns. A codepoint
// finds its glyph through the cmap, Unicode's subtable in format 4 or 12. A glyph is simple, a set
// of contours, or a composite of other glyphs, each placed by a transform. rc_ttf_parts flattens a
// composite, through any nesting, into the simple glyphs it is made of, and rc_ttf_outline turns a
// simple glyph into the lines and quadratic curves of its contours.
//
// Font data is untrusted. Every read is checked, and anything malformed is an error, never a trap
// or a read outside the data. Flattening is bounded: a composite may nest RC_TTF_MAX_DEPTH deep,
// read RC_TTF_MAX_COMPONENTS components in all and flatten to RC_TTF_MAX_PARTS simple glyphs,
// which also catches one that contains itself.
//
// Coordinates are in font units, y up, as the font has them, until a transform says otherwise.
// Hinting, kerning, CFF outlines and variable fonts are not read.

#ifndef RC_APP_FONT_TTF_H_
#define RC_APP_FONT_TTF_H_

#include "richc/bytes.h"
#include "richc/math/box2f.h"
#include "richc/math/mat23f.h"

// ---- errors ----

typedef enum rc_ttf_error {
    RC_TTF_ERROR_NONE = 0,
    RC_TTF_ERROR_NOT_TRUETYPE,   // not an sfnt with glyf outlines: a CFF font or a collection, say
    RC_TTF_ERROR_TRUNCATED,      // the table directory, or a table, runs past the end of the data
    RC_TTF_ERROR_BAD_TABLE,      // a table every font needs is missing or malformed
    RC_TTF_ERROR_NO_UNICODE,     // no Unicode cmap subtable in format 4 or 12
    RC_TTF_ERROR_BAD_GLYPH       // a glyph is malformed, or flattening it goes past a limit
} rc_ttf_error;

enum {
    RC_TTF_MAX_DEPTH = 8,          // composites within composites, the outermost counting as 1
    RC_TTF_MAX_COMPONENTS = 256,   // components read while flattening one glyph, at every depth
    RC_TTF_MAX_PARTS = 64          // the simple glyphs a composite flattens to
};

// ---- the font ----

// A parsed font: its metrics, and views of the tables glyphs are read from.
typedef struct rc_ttf {
    rc_view_bytes cmap;       // the Unicode subtable used, from its start
    rc_view_bytes loca;
    rc_view_bytes glyf;
    rc_view_bytes hmtx;
    uint32_t glyph_count;
    uint32_t metric_count;    // glyphs with an advance of their own; the rest share the last one
    int32_t units_per_em;
    int32_t ascent;           // from the baseline up
    int32_t descent;          // from the baseline down, so negative
    int32_t line_gap;         // added between one line's descent and the next one's ascent
    uint8_t cmap_format;      // 4 or 12
    bool long_offsets;        // loca holds 32-bit offsets, rather than 16-bit halves of them
} rc_ttf;

typedef struct rc_ttf_result {
    rc_ttf ttf;               // {0} on any error
    uint8_t error;            // rc_ttf_error
} rc_ttf_result;

// Parse a TrueType font from data, which the result's views point into.
rc_ttf_result rc_ttf_parse(rc_view_bytes data);

// The glyph codepoint maps to, or 0, the .notdef glyph, if it maps to none.
uint32_t rc_ttf_glyph(const rc_ttf *ttf, uint32_t codepoint);

// How far the pen moves after glyph, in font units. glyph must be below the glyph count.
int32_t rc_ttf_advance(const rc_ttf *ttf, uint32_t glyph);

// ---- parts ----

// A simple glyph that is part of another, and the transform that places it there.
typedef struct rc_ttf_part {
    uint32_t glyph;
    rc_mat23f transform;
} rc_ttf_part;

#define RC_ARRAY_TYPE rc_ttf_part
#define RC_ARRAY_NAME ttf_part
#include "richc/array.template.h"

typedef struct rc_ttf_parts_result {
    rc_view_ttf_part parts;   // {0} on any error
    uint8_t error;            // rc_ttf_error
} rc_ttf_parts_result;

// The simple glyphs glyph is made of, in the order it draws them, placed from the pen as the
// font's metrics place glyph: moved across so that its left edge is its left side bearing from
// the pen, as FreeType and HarfBuzz place it. A simple glyph is one part, itself, and a glyph with
// no outline, such as a space, has none. The parts go in arena, and are the only thing taken from
// it; on an error, arena is left as it was.
rc_ttf_parts_result rc_ttf_parts(const rc_ttf *ttf, uint32_t glyph, rc_arena *arena, rc_arena scratch);

// ---- outlines ----

// A line, or a quadratic curve through control, from start to end.
typedef struct rc_ttf_edge {
    rc_vec2f start;
    rc_vec2f control;         // unused for a line
    rc_vec2f end;
    bool curved;
} rc_ttf_edge;

#define RC_ARRAY_TYPE rc_ttf_edge
#define RC_ARRAY_NAME ttf_edge
#include "richc/array.template.h"

typedef struct rc_ttf_outline_result {
    rc_view_ttf_edge edges;   // contour by contour, each from where the last ended; {0} on error
    rc_box2f bounds;          // of every point, control points too, under the transform
    uint8_t error;            // rc_ttf_error
} rc_ttf_outline_result;

// The outline of glyph, a simple glyph, under transform: the font's own coordinates, before
// rc_ttf_parts places them. Each contour closes on its first edge's start. Lines of no length,
// and curves whose points all coincide, are left out, so a glyph with no outline, or only such
// points, has no edges. A composite is RC_TTF_ERROR_BAD_GLYPH: take its parts first. The edges go
// in arena, and are the only thing taken from it; on an error, arena is left as it was.
rc_ttf_outline_result rc_ttf_outline(const rc_ttf *ttf, uint32_t glyph, rc_mat23f transform, rc_arena *arena, rc_arena scratch);

#endif // RC_APP_FONT_TTF_H_
