// font/font.c
//
// A font is built in stages, each from what the last left in scratch:
//
// - The codepoints asked for are sorted, and merged into ranges that neither overlap nor touch.
// - Each codepoint's TrueType glyph is found, and the first time a glyph is met it is read: its
//   parts flattened, and each part's outline checked. A part that is only moved is drawn from its
//   simple glyph's own rectangle of the atlas, which every such use shares; any other part gets a
//   rectangle of its own, rasterised under its transform. A rectangle, an entry here, is the
//   outline's bounds grown by the spread on every side.
// - The rectangles are packed, in the atlas size asked for or the smallest that fits.
// - The tables are written in arena: a run wherever the codepoints that have glyphs restart, a
//   glyph for each codepoint, and each glyph's quads.
// - The atlas is made, and each rectangle rasterised into its part of it.
//
// Everything but the tables and the atlas lives in scratch. The ttf and rect_pack calls hand back
// their results in an arena they are given by pointer, beside a scratch of their own, so each
// helper here passes them &scratch for the results and *arena by value as their scratch: arena
// and scratch take turns, and whatever a helper reads that way goes when it returns. Nothing can
// fail once the rectangles are packed, so arena takes nothing until then: the tables, and last of
// all the atlas, so that the caller can drop the atlas alone.

#include "richc/font/font.h"

#include "richc/array/u32.h"
#include "richc/rect_pack.h"

#include "sdf.h"

enum {
    RC_FONT_LEAST_ATLAS_SIZE = 256,

    // As far as an outline may reach from its origin, in texels, so that its bounds convert to
    // integers safely. Any glyph that far out is far too big for an atlas anyway.
    RC_FONT_MAX_REACH = 1 << 24
};

// What reading a TrueType glyph's outline found.
typedef enum rc_font_outline {
    RC_FONT_OUTLINE_NONE = 0,   // not read yet
    RC_FONT_OUTLINE_BAD,        // malformed
    RC_FONT_OUTLINE_EMPTY,      // no edges, so nothing to draw
    RC_FONT_OUTLINE_INKED
} rc_font_outline;

// What reading a TrueType glyph whole, as a codepoint draws it, found.
typedef enum rc_font_drawing {
    RC_FONT_DRAWING_NONE = 0,   // not read yet
    RC_FONT_DRAWING_BAD,        // malformed, so its codepoints are left out
    RC_FONT_DRAWING_GOOD
} rc_font_drawing;

// What has been found of one of the TrueType font's glyphs.
typedef struct rc_font_source {
    uint32_t plain_entry;   // drawn from when it is part of a glyph only moved, or RC_INDEX_NONE
    uint32_t first_entry;   // drawn whole, the first of its parts' own entries, which run in order
    uint32_t quad_count;    // drawn whole
    uint8_t outline;        // rc_font_outline, of it as a simple glyph
    uint8_t drawing;        // rc_font_drawing
} rc_font_source;

#define RC_ARRAY_TYPE rc_font_source
#define RC_ARRAY_NAME font_source
#include "richc/array.template.h"

// A rectangle of the atlas: a simple glyph under transform, from font units to texels, whose
// field starts at origin, from the transform's own origin, and is size across.
typedef struct rc_font_entry {
    uint32_t glyph;
    rc_mat23f transform;
    rc_vec2i origin;
    rc_vec2i size;
} rc_font_entry;

#define RC_ARRAY_TYPE rc_font_entry
#define RC_ARRAY_NAME font_entry
#include "richc/array.template.h"

// What every stage reads: the font, how it is scaled into texels, and what is known of its glyphs.
typedef struct rc_font_maker {
    const rc_ttf *ttf;
    float size;
    float scale;                      // texels per font unit
    rc_mat22f flip;                   // font units, y up, to texels, y down
    int32_t spread;
    rc_span_font_source sources;      // by TrueType glyph
    rc_array_font_entry entries;
} rc_font_maker;

// How many of each table entry the font has, sentinels left out.
typedef struct rc_font_counts {
    uint32_t runs;
    uint32_t glyphs;
    uint32_t quads;
} rc_font_counts;

// Where the rectangles went, if they fitted.
typedef struct rc_font_packing {
    rc_view_vec2i positions;
    rc_vec2i atlas_size;
    bool packed;
} rc_font_packing;

// What the font will hold, all worked out before anything goes in arena.
typedef struct rc_font_plan {
    rc_view_codepoint_range ranges;   // merged
    rc_view_u32 glyphs;               // the TrueType glyph of each codepoint in ranges
    rc_font_counts counts;
    rc_font_packing packing;
} rc_font_plan;

// The tables being written, and where each entry went in the atlas.
typedef struct rc_font_tables {
    rc_span_font_run runs;
    rc_span_font_glyph glyphs;
    rc_span_font_quad quads;
    rc_view_vec2i positions;
} rc_font_tables;

// The default codepoints
static const rc_codepoint_range rc_font_ascii[] = {RC_CODEPOINTS_ASCII};

// Sort ranges by their first codepoint
#define RC_SORT_TYPE rc_codepoint_range
#define RC_SORT_NAME rc_font_sort_ranges
#define RC_SORT_SPAN rc_span_codepoint_range
#define RC_SORT_KEY(range) ((range).first)
#define RC_SORT_KEY_TYPE uint32_t
#include "richc/algorithm/sort.template.h"

// uint32_t rc_font_upper_bound_run(rc_view_font_run view, uint32_t key), by first codepoint
#define RC_UPPER_BOUND_TYPE rc_font_run
#define RC_UPPER_BOUND_NAME rc_font_upper_bound_run
#define RC_UPPER_BOUND_VIEW rc_view_font_run
#define RC_UPPER_BOUND_KEY(run) ((run).first_codepoint)
#define RC_UPPER_BOUND_KEY_TYPE uint32_t
#include "richc/algorithm/upper_bound.template.h"


// ---- the desc ----

// True if range holds Unicode codepoints, first to last.
static bool rc_font_is_range_sound(rc_codepoint_range range)
{
    return range.first <= range.last && range.last < RC_FONT_END_CODEPOINT;
}


// True if side is a side an atlas may have.
static bool rc_font_is_atlas_side(int32_t side)
{
    return side > 0 && side <= RC_FONT_MAX_ATLAS_SIZE;
}


// True if size is {0}, for the automatic size, or one an atlas may have.
static bool rc_font_is_atlas_size_sound(rc_vec2i size)
{
    if (size.x == 0 && size.y == 0) {
        return true;
    }

    return rc_font_is_atlas_side(size.x) && rc_font_is_atlas_side(size.y);
}


// True if every field of desc is in range, zero included.
static bool rc_font_is_desc_sound(const rc_font_desc *desc)
{
    for (uint32_t i = 0; i < desc->codepoints.num; i++) {
        if (!rc_font_is_range_sound(rc_view_codepoint_range_get(desc->codepoints, i))) {
            return false;
        }
    }

    // Written so that a NaN size fails
    if (!(desc->size >= 0.0f && desc->size <= (float)RC_FONT_MAX_SIZE)) {
        return false;
    }

    if (!rc_font_is_atlas_size_sound(desc->atlas_size)) {
        return false;
    }

    return desc->gap >= 0 && desc->gap <= RC_FONT_MAX_ATLAS_SIZE;
}


// desc with its zero fields given their defaults.
static rc_font_desc rc_font_desc_resolved(const rc_font_desc *desc)
{
    rc_view_codepoint_range ascii = rc_view_codepoint_range_from_ptr(rc_font_ascii, RC_COUNT(rc_font_ascii));

    return (rc_font_desc) {
        .size = desc->size > 0.0f ? desc->size : (float)RC_FONT_DEFAULT_SIZE,
        .codepoints = desc->codepoints.num > 0 ? desc->codepoints : ascii,
        .atlas_size = desc->atlas_size,
        .gap = desc->gap > 0 ? desc->gap : RC_FONT_DEFAULT_GAP
    };
}


// The error building a font gives when its TrueType data can't be parsed.
static uint8_t rc_font_error_of(uint8_t ttf_error)
{
    switch ((rc_ttf_error)ttf_error) {
    case RC_TTF_ERROR_NOT_TRUETYPE:
        return RC_FONT_ERROR_NOT_TRUETYPE;
    case RC_TTF_ERROR_TRUNCATED:
        return RC_FONT_ERROR_TRUNCATED;
    case RC_TTF_ERROR_NO_UNICODE:
        return RC_FONT_ERROR_NO_UNICODE;
    case RC_TTF_ERROR_NONE:
    case RC_TTF_ERROR_BAD_TABLE:
    case RC_TTF_ERROR_BAD_GLYPH:
        break;
    }

    return RC_FONT_ERROR_BAD_TABLE;
}


// ---- codepoints ----

// ranges sorted and merged, so that none overlap or touch, in arena.
static rc_view_codepoint_range rc_font_merged(rc_view_codepoint_range ranges, rc_arena *arena)
{
    rc_span_codepoint_range sorted = rc_array_codepoint_range_from_view(ranges, 0, arena).span;
    uint32_t count = 0;

    rc_font_sort_ranges(sorted);

    for (uint32_t i = 0; i < sorted.num; i++) {
        rc_codepoint_range range = rc_span_codepoint_range_get(sorted, i);
        rc_codepoint_range *last = count > 0 ? rc_span_codepoint_range_at(sorted, count - 1) : NULL;

        if (last != NULL && range.first <= last->last + 1) {
            last->last = range.last > last->last ? range.last : last->last;
        }
        else {
            rc_span_codepoint_range_set(sorted, count, range);
            count++;
        }
    }

    return rc_view_codepoint_range_first(sorted.view, count);
}


// How many codepoints ranges hold.
static uint32_t rc_font_codepoint_count(rc_view_codepoint_range ranges)
{
    uint32_t count = 0;

    for (uint32_t i = 0; i < ranges.num; i++) {
        rc_codepoint_range range = rc_view_codepoint_range_get(ranges, i);

        count += range.last - range.first + 1;
    }

    return count;
}


// ---- rectangles ----

// True if bounds lie close enough to their origin to convert to integers.
static bool rc_font_is_within_reach(rc_box2f bounds)
{
    rc_vec2f min = rc_box2f_min(bounds);
    rc_vec2f max = rc_box2f_max(bounds);
    float reach = (float)RC_FONT_MAX_REACH;

    return min.x >= -reach && min.y >= -reach && max.x <= reach && max.y <= reach;
}


// The entry for glyph under transform, whose outline has those bounds: grown by spread to whole
// texels, or bigger than any atlas if it reaches too far to tell.
static rc_font_entry rc_font_entry_of(uint32_t glyph, rc_mat23f transform, rc_box2f bounds, int32_t spread)
{
    rc_vec2i too_big = rc_vec2i_make(RC_FONT_MAX_ATLAS_SIZE + 1, RC_FONT_MAX_ATLAS_SIZE + 1);
    rc_vec2f min = rc_vec2f_component_floor(rc_box2f_min(bounds));
    rc_vec2f max = rc_vec2f_component_ceil(rc_box2f_max(bounds));
    bool reachable = rc_font_is_within_reach(bounds);
    rc_vec2i origin = reachable ? rc_vec2i_make((int32_t)min.x - spread, (int32_t)min.y - spread) : rc_vec2i_make_zero();
    rc_vec2i extent = reachable ? rc_vec2i_make((int32_t)(max.x - min.x) + 2 * spread, (int32_t)(max.y - min.y) + 2 * spread) : too_big;

    return (rc_font_entry) {
        .glyph = glyph,
        .transform = transform,
        .origin = origin,
        .size = rc_vec2i_component_min(extent, too_big)
    };
}


// Add the entry for glyph, whose outline is readable, under transform, to the entries, which grow
// in arena. Returns its index.
static uint32_t rc_font_add_entry(rc_font_maker *maker, uint32_t glyph, rc_mat23f transform, rc_arena *arena, rc_arena scratch)
{
    rc_ttf_outline_result outline = rc_ttf_outline(maker->ttf, glyph, transform, &scratch, *arena);
    rc_font_entry entry = rc_font_entry_of(glyph, transform, outline.bounds, maker->spread);

    RC_ASSERT(outline.error == RC_TTF_ERROR_NONE);
    return rc_array_font_entry_push(&maker->entries, entry, arena);
}


// ---- reading glyphs ----

// The outline of glyph as a simple glyph, read the first time it is asked for.
static rc_font_outline rc_font_outline_of(rc_font_maker *maker, uint32_t glyph, rc_arena *arena, rc_arena scratch)
{
    rc_font_source *source = rc_span_font_source_at(maker->sources, glyph);

    if (source->outline == RC_FONT_OUTLINE_NONE) {
        rc_ttf_outline_result outline = rc_ttf_outline(maker->ttf, glyph, rc_mat23f_make_identity(), &scratch, *arena);

        source->outline = outline.error != RC_TTF_ERROR_NONE ? RC_FONT_OUTLINE_BAD
                          : outline.edges.num == 0 ? RC_FONT_OUTLINE_EMPTY
                          : RC_FONT_OUTLINE_INKED;
    }

    return (rc_font_outline)source->outline;
}


// True if the parts of a glyph were read, and each one's outline can be.
static bool rc_font_are_readable(rc_font_maker *maker, rc_ttf_parts_result parts, rc_arena *arena, rc_arena scratch)
{
    if (parts.error != RC_TTF_ERROR_NONE) {
        return false;
    }

    for (uint32_t i = 0; i < parts.parts.num; i++) {
        uint32_t glyph = rc_view_ttf_part_get(parts.parts, i).glyph;

        if (rc_font_outline_of(maker, glyph, arena, scratch) == RC_FONT_OUTLINE_BAD) {
            return false;
        }
    }

    return true;
}


// True if a part with this transform is only moved, so it can be drawn from its glyph's own entry.
static bool rc_font_is_only_moved(rc_mat23f transform)
{
    return rc_vec2f_is_equal(transform.rot.cx, rc_vec2f_make(1.0f, 0.0f)) && rc_vec2f_is_equal(transform.rot.cy, rc_vec2f_make(0.0f, 1.0f));
}


// True if part draws anything: its outline, read already, has edges.
static bool rc_font_is_inked(const rc_font_maker *maker, rc_ttf_part part)
{
    return rc_span_font_source_get(maker->sources, part.glyph).outline == RC_FONT_OUTLINE_INKED;
}


// Add the entries of parts that are scaled, turned or mirrored, in order, then any missing for
// those only moved, to the entries, which grow in arena. Returns how many quads the parts draw.
static uint32_t rc_font_add_entries(rc_font_maker *maker, rc_view_ttf_part parts, rc_arena *arena, rc_arena scratch)
{
    uint32_t quad_count = 0;

    for (uint32_t i = 0; i < parts.num; i++) {
        rc_ttf_part part = rc_view_ttf_part_get(parts, i);

        if (rc_font_is_inked(maker, part) && !rc_font_is_only_moved(part.transform)) {
            rc_font_add_entry(maker, part.glyph, rc_mat22f_mat23f_mul(maker->flip, part.transform), arena, scratch);
        }
    }

    for (uint32_t i = 0; i < parts.num; i++) {
        rc_ttf_part part = rc_view_ttf_part_get(parts, i);
        rc_font_source *source = rc_span_font_source_at(maker->sources, part.glyph);

        if (!rc_font_is_inked(maker, part)) {
            continue;
        }

        if (rc_font_is_only_moved(part.transform) && source->plain_entry == RC_INDEX_NONE) {
            source->plain_entry = rc_font_add_entry(maker, part.glyph, rc_mat23f_from_mat22f(maker->flip), arena, scratch);
        }

        quad_count++;
    }

    return quad_count;
}


// Read glyph, the first time a codepoint draws it: whether it can be drawn, and its entries, which
// grow in arena, if so.
static void rc_font_read_glyph(rc_font_maker *maker, uint32_t glyph, rc_arena *arena, rc_arena scratch)
{
    rc_ttf_parts_result parts = rc_ttf_parts(maker->ttf, glyph, &scratch, *arena);
    bool readable = rc_font_are_readable(maker, parts, arena, scratch);
    uint32_t first_entry = maker->entries.num;
    uint32_t quad_count = readable ? rc_font_add_entries(maker, parts.parts, arena, scratch) : 0;
    rc_font_source *source = rc_span_font_source_at(maker->sources, glyph);

    source->drawing = readable ? RC_FONT_DRAWING_GOOD : RC_FONT_DRAWING_BAD;
    source->first_entry = first_entry;
    source->quad_count = quad_count;
}


// True if glyph, read already, is one a codepoint can draw.
static bool rc_font_is_drawn(const rc_font_maker *maker, uint32_t glyph)
{
    if (glyph == 0) {
        return false;
    }

    return rc_span_font_source_get(maker->sources, glyph).drawing == RC_FONT_DRAWING_GOOD;
}


// The TrueType glyph of each codepoint in ranges, in arena, each glyph read the first time it is
// met, and .notdef first of all. The entries grow in arena after it.
static rc_view_u32 rc_font_read_codepoints(rc_font_maker *maker, rc_view_codepoint_range ranges, rc_arena *arena, rc_arena scratch)
{
    rc_span_u32 glyphs = rc_span_u32_make(rc_font_codepoint_count(ranges), arena);
    uint32_t index = 0;

    rc_font_read_glyph(maker, 0, arena, scratch);

    for (uint32_t i = 0; i < ranges.num; i++) {
        rc_codepoint_range range = rc_view_codepoint_range_get(ranges, i);

        for (uint32_t codepoint = range.first; codepoint <= range.last; codepoint++) {
            uint32_t glyph = rc_ttf_glyph(maker->ttf, codepoint);

            if (rc_span_font_source_get(maker->sources, glyph).drawing == RC_FONT_DRAWING_NONE) {
                rc_font_read_glyph(maker, glyph, arena, scratch);
            }

            rc_span_u32_set(glyphs, index, glyph);
            index++;
        }
    }

    return glyphs.view;
}


// A maker for ttf at size, with nothing read yet, in arena. Its entries come last there, so they
// grow in place.
static rc_font_maker rc_font_maker_make(const rc_ttf *ttf, float size, rc_arena *arena)
{
    float scale = size / (float)ttf->units_per_em;
    rc_font_source unread = {.plain_entry = RC_INDEX_NONE};
    rc_span_font_source sources = rc_span_font_source_make(ttf->glyph_count, arena);

    for (uint32_t i = 0; i < sources.num; i++) {
        rc_span_font_source_set(sources, i, unread);
    }

    return (rc_font_maker) {
        .ttf = ttf,
        .size = size,
        .scale = scale,
        .flip = rc_mat22f_make(rc_vec2f_make(scale, 0.0f), rc_vec2f_make(0.0f, -scale)),
        .spread = (int32_t)rc_max_f32(2.0f, rc_ceil_f32(size / 8.0f)),
        .sources = sources,
        .entries = rc_array_font_entry_make(0, NULL)
    };
}


// ---- counting ----

// True if the codepoint at index in glyphs, the TrueType glyph of each codepoint asked for, starts
// a run: it is drawn, and is the first of its range or follows one that isn't.
static bool rc_font_starts_run(const rc_font_maker *maker, rc_view_u32 glyphs, uint32_t index, bool first_of_range)
{
    if (!rc_font_is_drawn(maker, rc_view_u32_get(glyphs, index))) {
        return false;
    }

    return first_of_range || !rc_font_is_drawn(maker, rc_view_u32_get(glyphs, index - 1));
}


// How many runs, glyphs and quads the font has, from the TrueType glyph of each codepoint
// in ranges.
static rc_font_counts rc_font_count(const rc_font_maker *maker, rc_view_codepoint_range ranges, rc_view_u32 glyphs)
{
    uint32_t runs = 0;
    uint32_t drawn = 1;
    uint32_t quads = rc_span_font_source_get(maker->sources, 0).quad_count;
    uint32_t index = 0;

    for (uint32_t i = 0; i < ranges.num; i++) {
        rc_codepoint_range range = rc_view_codepoint_range_get(ranges, i);

        for (uint32_t codepoint = range.first; codepoint <= range.last; codepoint++) {
            uint32_t glyph = rc_view_u32_get(glyphs, index);

            if (rc_font_starts_run(maker, glyphs, index, codepoint == range.first)) {
                runs++;
            }

            if (rc_font_is_drawn(maker, glyph)) {
                drawn++;
                quads += rc_span_font_source_get(maker->sources, glyph).quad_count;
            }

            index++;
        }
    }

    return (rc_font_counts) {.runs = runs, .glyphs = drawn, .quads = quads};
}


// ---- packing ----

// The sizes of entries, in arena.
static rc_view_vec2i rc_font_sizes(rc_view_font_entry entries, rc_arena *arena)
{
    rc_span_vec2i sizes = rc_span_vec2i_make(entries.num, arena);

    for (uint32_t i = 0; i < entries.num; i++) {
        rc_span_vec2i_set(sizes, i, rc_view_font_entry_get(entries, i).size);
    }

    return sizes.view;
}


// The atlas size after size in the sequence the automatic sizes come from: 256 x 256, 512 x 256,
// 512 x 512 and so on, square or twice as wide as tall.
static rc_vec2i rc_font_next_atlas_size(rc_vec2i size)
{
    return size.x == size.y ? rc_vec2i_make(size.x * 2, size.y) : rc_vec2i_make(size.x, size.y * 2);
}


// True if an atlas of size might hold every one of sizes: it is wide, tall and big enough.
static bool rc_font_might_hold(rc_vec2i size, rc_view_vec2i sizes)
{
    uint64_t area = 0;

    for (uint32_t i = 0; i < sizes.num; i++) {
        rc_vec2i each = rc_view_vec2i_get(sizes, i);

        if (each.x > size.x || each.y > size.y) {
            return false;
        }

        area += (uint64_t)each.x * (uint64_t)each.y;
    }

    return area <= (uint64_t)size.x * (uint64_t)size.y;
}


// The first automatic atlas size that might hold every one of sizes, or one past the largest. Each
// is at least as wide as it is tall, so its width reaches the limit first.
static rc_vec2i rc_font_least_atlas_size(rc_view_vec2i sizes)
{
    rc_vec2i size = rc_vec2i_make(RC_FONT_LEAST_ATLAS_SIZE, RC_FONT_LEAST_ATLAS_SIZE);

    while (size.x <= RC_FONT_MAX_ATLAS_SIZE && !rc_font_might_hold(size, sizes)) {
        size = rc_font_next_atlas_size(size);
    }

    return size;
}


// Pack sizes into an atlas of size, with gap between them, the positions in arena.
static rc_font_packing rc_font_pack_into(rc_view_vec2i sizes, rc_vec2i size, int32_t gap, rc_arena *arena, rc_arena scratch)
{
    rc_rect_pack_result packed = rc_rect_pack(sizes, size, gap, arena, scratch);

    return (rc_font_packing) {.positions = packed.positions, .atlas_size = size, .packed = packed.packed};
}


// Pack sizes into the smallest automatic atlas size they fit, the positions in arena.
static rc_font_packing rc_font_pack_automatic(rc_view_vec2i sizes, int32_t gap, rc_arena *arena, rc_arena scratch)
{
    for (rc_vec2i size = rc_font_least_atlas_size(sizes); size.x <= RC_FONT_MAX_ATLAS_SIZE; size = rc_font_next_atlas_size(size)) {
        rc_font_packing packing = rc_font_pack_into(sizes, size, gap, arena, scratch);

        if (packing.packed) {
            return packing;
        }
    }

    return (rc_font_packing) {0};
}


// Pack the entries into an atlas of atlas_size, or of the smallest automatic size if that is {0},
// the positions in arena.
static rc_font_packing rc_font_pack(rc_view_font_entry entries, rc_vec2i atlas_size, int32_t gap, rc_arena *arena, rc_arena scratch)
{
    rc_view_vec2i sizes = rc_font_sizes(entries, &scratch);

    if (atlas_size.x > 0) {
        return rc_font_pack_into(sizes, atlas_size, gap, arena, scratch);
    }

    return rc_font_pack_automatic(sizes, gap, arena, scratch);
}


// ---- tables ----

// The box of the atlas entry is drawn from, placed with its transform's origin at the pen.
static rc_box2f rc_font_entry_box(rc_font_entry entry)
{
    return rc_box2f_make_pos_size(rc_vec2f_from_vec2i(entry.origin), rc_vec2f_from_vec2i(entry.size));
}


// The quad drawing entry, which packing put at position, moved by offset.
static rc_font_quad rc_font_quad_of(rc_font_entry entry, rc_vec2i position, rc_vec2f offset)
{
    return (rc_font_quad) {
        .box = rc_box2f_translate(rc_font_entry_box(entry), offset),
        .texels = rc_box2i_make_pos_size(position, entry.size)
    };
}


// The quad drawing part: from its simple glyph's shared entry if it is only moved, or else
// from own_entry.
static rc_font_quad rc_font_part_quad(const rc_font_maker *maker, rc_ttf_part part, uint32_t own_entry, rc_view_vec2i positions)
{
    bool moved = rc_font_is_only_moved(part.transform);
    uint32_t entry = moved ? rc_span_font_source_get(maker->sources, part.glyph).plain_entry : own_entry;
    rc_vec2f offset = moved ? rc_mat22f_vec2f_mul(maker->flip, part.transform.trans) : rc_vec2f_make_zero();

    return rc_font_quad_of(rc_array_font_entry_get(&maker->entries, entry), rc_view_vec2i_get(positions, entry), offset);
}


// Write the quads of glyph, drawn whole, into the tables from index on, returning the index
// after them.
static uint32_t rc_font_write_quads(const rc_font_maker *maker, uint32_t glyph, rc_font_tables tables, uint32_t index, rc_arena *arena,
                                    rc_arena scratch)
{
    rc_ttf_parts_result parts = rc_ttf_parts(maker->ttf, glyph, &scratch, *arena);
    uint32_t own_entry = rc_span_font_source_get(maker->sources, glyph).first_entry;
    uint32_t next = index;

    RC_ASSERT(parts.error == RC_TTF_ERROR_NONE);

    for (uint32_t i = 0; i < parts.parts.num; i++) {
        rc_ttf_part part = rc_view_ttf_part_get(parts.parts, i);

        if (!rc_font_is_inked(maker, part)) {
            continue;
        }

        rc_span_font_quad_set(tables.quads, next, rc_font_part_quad(maker, part, own_entry, tables.positions));
        own_entry += rc_font_is_only_moved(part.transform) ? 0 : 1;
        next++;
    }

    return next;
}


// Write glyph number index, drawing the TrueType glyph source, and its quads from first_quad on,
// returning the index after its quads.
static uint32_t rc_font_write_glyph(const rc_font_maker *maker, rc_font_tables tables, uint32_t index, uint32_t source,
                                    uint32_t first_quad, rc_arena *arena, rc_arena scratch)
{
    float advance = (float)rc_ttf_advance(maker->ttf, source) * maker->scale;
    bool drawn = rc_span_font_source_get(maker->sources, source).drawing == RC_FONT_DRAWING_GOOD;

    rc_span_font_glyph_set(tables.glyphs, index, (rc_font_glyph) {.advance = advance, .first_quad = first_quad});
    return drawn ? rc_font_write_quads(maker, source, tables, first_quad, arena, scratch) : first_quad;
}


// The tables of the font plan describes, in arena: a run wherever the codepoints that have glyphs
// restart, a glyph for each of them after .notdef, and each glyph's quads, then the sentinels.
static rc_font_tables rc_font_write_tables(const rc_font_maker *maker, const rc_font_plan *plan, rc_arena *arena, rc_arena scratch)
{
    rc_font_tables tables = {
        .runs = rc_span_font_run_make(plan->counts.runs + 1, arena),
        .glyphs = rc_span_font_glyph_make(plan->counts.glyphs + 1, arena),
        .quads = rc_span_font_quad_make(plan->counts.quads, arena),
        .positions = plan->packing.positions
    };
    uint32_t run = 0;
    uint32_t glyph = 1;
    uint32_t quad = rc_font_write_glyph(maker, tables, 0, 0, 0, arena, scratch);
    uint32_t index = 0;

    for (uint32_t i = 0; i < plan->ranges.num; i++) {
        rc_codepoint_range range = rc_view_codepoint_range_get(plan->ranges, i);

        for (uint32_t codepoint = range.first; codepoint <= range.last; codepoint++) {
            uint32_t source = rc_view_u32_get(plan->glyphs, index);

            if (rc_font_starts_run(maker, plan->glyphs, index, codepoint == range.first)) {
                rc_span_font_run_set(tables.runs, run, (rc_font_run) {.first_codepoint = codepoint, .first_glyph = glyph});
                run++;
            }

            if (rc_font_is_drawn(maker, source)) {
                quad = rc_font_write_glyph(maker, tables, glyph, source, quad, arena, scratch);
                glyph++;
            }

            index++;
        }
    }

    rc_span_font_run_set(tables.runs, run, (rc_font_run) {.first_codepoint = RC_FONT_END_CODEPOINT, .first_glyph = glyph});
    rc_span_font_glyph_set(tables.glyphs, glyph, (rc_font_glyph) {.first_quad = quad});
    return tables;
}


// ---- the atlas ----

// Rasterise entry into image, its rectangle of the atlas.
static void rc_font_rasterise_entry(const rc_font_maker *maker, rc_font_entry entry, rc_image image, rc_arena *arena, rc_arena scratch)
{
    rc_vec2f trans = rc_vec2f_sub(entry.transform.trans, rc_vec2f_from_vec2i(entry.origin));
    rc_ttf_outline_result outline = rc_ttf_outline(maker->ttf, entry.glyph, rc_mat23f_make(entry.transform.rot, trans), &scratch, *arena);

    RC_ASSERT(outline.error == RC_TTF_ERROR_NONE);
    rc_sdf_rasterise(image, outline.edges, (float)maker->spread, *arena);
}


// Rasterise every entry into atlas, each at its position.
static void rc_font_rasterise(const rc_font_maker *maker, rc_image atlas, rc_view_vec2i positions, rc_arena *arena, rc_arena scratch)
{
    for (uint32_t i = 0; i < maker->entries.num; i++) {
        rc_font_entry entry = rc_array_font_entry_get(&maker->entries, i);
        rc_image image = rc_image_subimage(atlas, rc_box2i_make_pos_size(rc_view_vec2i_get(positions, i), entry.size));

        rc_font_rasterise_entry(maker, entry, image, arena, scratch);
    }
}


// ---- building ----

// The font plan describes, its tables in arena, then its atlas, last of all.
static rc_font_result rc_font_finish(const rc_font_maker *maker, const rc_font_plan *plan, rc_arena *arena, rc_arena scratch)
{
    rc_font_tables tables = rc_font_write_tables(maker, plan, arena, scratch);
    rc_arena_mark atlas_mark = rc_arena_save(arena);
    rc_image atlas = rc_image_make_zero(plan->packing.atlas_size, RC_PIXEL_FORMAT_R8, arena);

    rc_font_rasterise(maker, atlas, plan->packing.positions, arena, scratch);

    return (rc_font_result) {
        .font = {
            .runs = tables.runs.view,
            .glyphs = tables.glyphs.view,
            .quads = tables.quads.view,
            .size = maker->size,
            .spread = (float)maker->spread,
            .ascent = (float)maker->ttf->ascent * maker->scale,
            .descent = -(float)maker->ttf->descent * maker->scale,
            .line_gap = (float)maker->ttf->line_gap * maker->scale,
            .atlas_size = plan->packing.atlas_size
        },
        .atlas = atlas,
        .atlas_mark = atlas_mark
    };
}


// The font desc asks for from ttf, unless its glyphs don't fit the atlas. Everything worked out
// before the tables are written lives in scratch.
static rc_font_result rc_font_make_from(const rc_ttf *ttf, rc_font_desc desc, rc_arena *arena, rc_arena scratch)
{
    rc_font_maker maker = rc_font_maker_make(ttf, desc.size, &scratch);
    rc_view_codepoint_range ranges = rc_font_merged(desc.codepoints, &scratch);
    rc_view_u32 glyphs = rc_font_read_codepoints(&maker, ranges, &scratch, *arena);
    rc_font_counts counts = rc_font_count(&maker, ranges, glyphs);
    rc_font_packing packing = rc_font_pack(maker.entries.view, desc.atlas_size, desc.gap, &scratch, *arena);
    rc_font_plan plan = {.ranges = ranges, .glyphs = glyphs, .counts = counts, .packing = packing};

    if (!packing.packed) {
        return (rc_font_result) {.error = RC_FONT_ERROR_TOO_BIG};
    }

    return rc_font_finish(&maker, &plan, arena, scratch);
}


// The font desc asks for from the font parsed, unless it couldn't be.
static rc_font_result rc_font_make_parsed(rc_ttf_result parsed, rc_font_desc desc, rc_arena *arena, rc_arena scratch)
{
    if (parsed.error != RC_TTF_ERROR_NONE) {
        return (rc_font_result) {.error = rc_font_error_of(parsed.error)};
    }

    return rc_font_make_from(&parsed.ttf, desc, arena, scratch);
}


rc_font_result rc_font_make(rc_view_bytes font_data, const rc_font_desc *desc, rc_arena *arena, rc_arena scratch)
{
    RC_ASSERT(!rc_arena_is_same(arena, &scratch));
    RC_ASSERT(rc_font_is_desc_sound(desc));

    return rc_font_make_parsed(rc_ttf_parse(font_data), rc_font_desc_resolved(desc), arena, scratch);
}


// ---- reading ----

uint32_t rc_font_find(const rc_font *font, uint32_t codepoint)
{
    rc_view_font_run runs = rc_view_font_run_drop_last(font->runs, 1);
    uint32_t after = rc_font_upper_bound_run(runs, codepoint);
    rc_font_run run = after > 0 ? rc_view_font_run_get(runs, after - 1) : (rc_font_run) {0};
    uint32_t next_glyph = after > 0 ? rc_view_font_run_get(font->runs, after).first_glyph : 0;
    uint32_t offset = codepoint - run.first_codepoint;

    return offset < next_glyph - run.first_glyph ? run.first_glyph + offset : 0;
}


rc_view_font_quad rc_font_quads(const rc_font *font, uint32_t glyph)
{
    if (font->glyphs.num == 0) {
        return (rc_view_font_quad) {0};
    }

    RC_ASSERT(glyph < font->glyphs.num - 1);

    return rc_view_font_quad_subview(font->quads, rc_view_font_glyph_get(font->glyphs, glyph).first_quad,
                                     rc_view_font_glyph_get(font->glyphs, glyph + 1).first_quad);
}
