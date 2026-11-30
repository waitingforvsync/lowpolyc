// test_ttf.c
//
// Tests for the TrueType reader (src/font/ttf.h): Roboto, against values read from it with
// another reader; small fonts assembled here, for the composites Roboto doesn't have and for the
// errors; and every truncation, and many corruptions, of both, which must give errors, never traps.

#include "font/ttf.h"

#include "richc/array/f32.h"
#include "richc/array/i32.h"
#include "richc/file.h"
#include "richc/random.h"
#include "richc/test.h"

// Each test builds or loads its fonts in one arena, with another for scratch.
RC_TEST_GROUP_DATA(ttf) {
    rc_arena arena;
    rc_arena scratch;
};


RC_TEST_GROUP_INIT(ttf, fix)
{
    fix->arena = rc_arena_make_default();
    fix->scratch = rc_arena_make_default();
}


RC_TEST_GROUP_DEINIT(ttf, fix)
{
    rc_arena_release(&fix->scratch);
    rc_arena_release(&fix->arena);
}


// What font files hold
enum {
    VERSION_TRUETYPE = 0x00010000,
    VERSION_APPLE = 0x74727565,     // 'true'
    VERSION_CFF = 0x4f54544f,       // 'OTTO'

    TAG_CMAP = 0x636d6170,
    TAG_GLYF = 0x676c7966,
    TAG_HEAD = 0x68656164,
    TAG_HHEA = 0x68686561,
    TAG_HMTX = 0x686d7478,
    TAG_LOCA = 0x6c6f6361,
    TAG_MAXP = 0x6d617870,

    TABLE_COUNT = 7
};

// The test font's tables, in the order the directory lists them
static const uint32_t table_tags[TABLE_COUNT] = {TAG_CMAP, TAG_GLYF, TAG_HEAD, TAG_HHEA, TAG_HMTX, TAG_LOCA, TAG_MAXP};

// Component flags
enum {
    WORDS = 0x0001,
    OFFSETS = 0x0002,
    SCALE = 0x0008,
    MORE = 0x0020,
    XY_SCALE = 0x0040,
    TWO_BY_TWO = 0x0080,
    SCALED_OFFSET = 0x0800,
    UNSCALED_OFFSET = 0x1000
};

// The test font's glyphs. Codepoint 'A' + i maps to glyph i.
enum {
    SQUARE,                 // 0, also .notdef: (0, 0) to (100, 100)
    SMALL_SQUARE,           // (10, 10) to (60, 60)
    DIAMOND,                // four off-curve points, so curves only
    PAIR,                   // the square at (200, 0), and the small square mirrored at (500, 0)
    NESTED,                 // the pair at half size, at (10, 20)
    MATCHED,                // the square, and the small square with its point 0 on the square's 2
    NESTED_MATCH,           // the square at (300, 0), then MATCHED, which matches among its own
    ITSELF,                 // a composite of itself
    EMPTY,                  // no outline, like a space
    CHAIN,                  // to CHAIN_END: nine composites, each of the next, ending at the square
    CHAIN_END = CHAIN + 8,
    MOST_PARTS,             // 64 copies of the square
    TOO_MANY_PARTS,         // 65
    TOO_MUCH_WORK,          // 20 copies of TWENTY_EMPTY: 420 components, with no parts at all
    TWENTY_EMPTY,           // 20 copies of the empty glyph
    SCALED_OFFSET_PAIR,     // the square at double size, its offset (10, 0) doubled too
    MIRROR_SCALED_OFFSET,   // the square scaled by -0.5, its offset (100, 50) halved, not turned
    BOTH_OFFSET_FLAGS,      // scaled and unscaled offset both set: unscaled wins
    ASYMMETRIC,             // the square under (0.5, 0.25; -0.75, 1.5), every entry different
    XY_SCALED,              // the square scaled nearly 2 across and 0.5 up, at (3, 4)
    BYTE_OFFSETS,           // the square at (-5, 7), the offsets signed bytes
    MANY_POINTS,            // 200 on-curve points along the x axis, one flag repeated for all
    BYTE_MATCH,             // MANY_POINTS, then the square with its point 0 on point 150
    BAD_MATCH,              // the square, and the small square matched by a point it lacks
    RESTORED,               // 40 squares, then a glyph past the end
    LONE_POINTS,            // a contour of one off-curve point, and one of a point twice over
    GLYPH_COUNT
};

// The largest F2Dot14 short of 2
#define NEARLY_TWO 1.99993896484375f


// ---- helpers ----

// Roboto's bytes, or {0} if they can't be loaded.
static rc_view_bytes load_roboto(rc_arena *arena)
{
    rc_file_load_binary_result loaded = rc_file_load_binary(RC_STR("data/fonts/Roboto-Regular.ttf"), 0, arena);

    return loaded.error == RC_FILE_ERROR_NONE ? loaded.contents.view : (rc_view_bytes) {0};
}


// Roboto, parsed.
static rc_ttf roboto(rc_arena *arena)
{
    rc_ttf_result parsed = rc_ttf_parse(load_roboto(arena));

    RC_CHECK(parsed.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
    return parsed.ttf;
}


// True if a and b are the same transform, exactly.
static bool is_same_transform(rc_mat23f a, rc_mat23f b)
{
    if (!rc_vec2f_is_equal(a.rot.cx, b.rot.cx) || !rc_vec2f_is_equal(a.rot.cy, b.rot.cy)) {
        return false;
    }

    return rc_vec2f_is_equal(a.trans, b.trans);
}


// The transform with linear part (xx, xy; yx, yy), column by column, then the move (x, y).
static rc_mat23f transform(float xx, float xy, float yx, float yy, float x, float y)
{
    return rc_mat23f_make(rc_mat22f_make(rc_vec2f_make(xx, xy), rc_vec2f_make(yx, yy)), rc_vec2f_make(x, y));
}


// The move (x, y).
static rc_mat23f move(float x, float y)
{
    return rc_mat23f_make_translation(rc_vec2f_make(x, y));
}


// True if each edge starts where the last ended, unless the last closed its contour, and the last
// edge closes its contour.
static bool is_closed(rc_view_ttf_edge edges)
{
    rc_vec2f contour_start = {0};
    bool in_contour = false;

    for (uint32_t i = 0; i < edges.num; i++) {
        rc_ttf_edge edge = rc_view_ttf_edge_get(edges, i);

        if (in_contour && !rc_vec2f_is_equal(edge.start, rc_view_ttf_edge_get(edges, i - 1).end)) {
            return false;
        }

        contour_start = in_contour ? contour_start : edge.start;
        in_contour = !rc_vec2f_is_equal(edge.end, contour_start);
    }

    return !in_contour;
}


// The number of contours in closed edges.
static uint32_t contour_count(rc_view_ttf_edge edges)
{
    uint32_t count = 0;
    rc_vec2f contour_start = {0};
    bool in_contour = false;

    for (uint32_t i = 0; i < edges.num; i++) {
        rc_ttf_edge edge = rc_view_ttf_edge_get(edges, i);

        count += in_contour ? 0 : 1;
        contour_start = in_contour ? contour_start : edge.start;
        in_contour = !rc_vec2f_is_equal(edge.end, contour_start);
    }

    return count;
}


// copy, with the byte at at set to value.
static rc_view_bytes with_byte(rc_array_bytes *copy, uint32_t at, uint8_t value)
{
    rc_array_bytes_set(copy, at, value);
    return copy->view;
}


// copy, with the big-endian uint16 at at set to value.
static rc_view_bytes with_u16(rc_array_bytes *copy, uint32_t at, uint32_t value)
{
    rc_array_bytes_set(copy, at, (uint8_t)(value >> 8));
    return with_byte(copy, at + 1, (uint8_t)value);
}


// copy, with the big-endian uint32 at at set to value.
static rc_view_bytes with_u32(rc_array_bytes *copy, uint32_t at, uint32_t value)
{
    with_u16(copy, at, value >> 16);
    return with_u16(copy, at + 2, value & 0xffff);
}


// The big-endian uint32 at at in bytes, or 0 past the end.
static uint32_t read_u32(rc_view_bytes bytes, uint32_t at)
{
    uint32_t high = at + 4 <= bytes.num ? (uint32_t)rc_view_bytes_get(bytes, at) << 8 | rc_view_bytes_get(bytes, at + 1) : 0;
    uint32_t low = at + 4 <= bytes.num ? (uint32_t)rc_view_bytes_get(bytes, at + 2) << 8 | rc_view_bytes_get(bytes, at + 3) : 0;

    return high << 16 | low;
}


// Where the directory record of the table tagged tag is in font, which must have it.
static uint32_t record_at(rc_view_bytes font, uint32_t tag)
{
    uint32_t count = (uint32_t)rc_view_bytes_get(font, 4) << 8 | rc_view_bytes_get(font, 5);

    for (uint32_t i = 0; i < count; i++) {
        if (read_u32(font, 12 + i * 16) == tag) {
            return 12 + i * 16;
        }
    }

    RC_CHECK_TRUE(false);
    return 0;
}


// Where the table tagged tag starts in font, which must have it.
static uint32_t table_at(rc_view_bytes font, uint32_t tag)
{
    return read_u32(font, record_at(font, tag) + 8);
}


// ---- building fonts ----

// Append value to bytes, big-endian.
static void put_u16(rc_array_bytes *bytes, uint32_t value, rc_arena *arena)
{
    rc_array_bytes_push(bytes, (uint8_t)(value >> 8), arena);
    rc_array_bytes_push(bytes, (uint8_t)value, arena);
}


// Append value to bytes, big-endian.
static void put_u32(rc_array_bytes *bytes, uint32_t value, rc_arena *arena)
{
    put_u16(bytes, value >> 16, arena);
    put_u16(bytes, value & 0xffff, arena);
}


// Append the deltas from each of values to the next, from 0, as words.
static void put_deltas(rc_array_bytes *bytes, rc_view_i32 values, rc_arena *arena)
{
    for (uint32_t i = 0; i < values.num; i++) {
        int32_t previous = i > 0 ? rc_view_i32_get(values, i - 1) : 0;

        put_u16(bytes, (uint32_t)(rc_view_i32_get(values, i) - previous) & 0xffff, arena);
    }
}


// Append a glyph header: the contour count, negative for a composite, and a box of zeros.
static void put_glyph_header(rc_array_bytes *bytes, int32_t contours, rc_arena *arena)
{
    put_u16(bytes, (uint32_t)contours & 0xffff, arena);
    for (uint32_t i = 0; i < 4; i++) {
        put_u16(bytes, 0, arena);
    }
}


// Append a simple glyph of one contour through the points (xs, ys), on the curve or not, with
// every flag written out and every coordinate a word.
static void put_contour(rc_array_bytes *bytes, rc_view_i32 xs, rc_view_i32 ys, bool on_curve, rc_arena *arena)
{
    put_glyph_header(bytes, 1, arena);
    put_u16(bytes, xs.num - 1, arena);
    put_u16(bytes, 0, arena);
    for (uint32_t i = 0; i < xs.num; i++) {
        rc_array_bytes_push(bytes, on_curve ? 0x01 : 0x00, arena);
    }

    put_deltas(bytes, xs, arena);
    put_deltas(bytes, ys, arena);
}


// Append a square from (x0, y0) to (x1, y1), its points going round from the first corner.
static void put_square(rc_array_bytes *bytes, int32_t x0, int32_t y0, int32_t x1, int32_t y1, rc_arena *arena)
{
    int32_t xs[] = {x0, x1, x1, x0};
    int32_t ys[] = {y0, y0, y1, y1};

    put_contour(bytes, (rc_view_i32) RC_VIEW(xs), (rc_view_i32) RC_VIEW(ys), true, arena);
}


// Append a glyph of count on-curve points along the x axis, point i at (i, 0): one flag, repeated
// for all, saying x is a positive byte and y doesn't change.
static void put_repeated(rc_array_bytes *bytes, uint32_t count, rc_arena *arena)
{
    put_glyph_header(bytes, 1, arena);
    put_u16(bytes, count - 1, arena);
    put_u16(bytes, 0, arena);
    rc_array_bytes_push(bytes, 0x01 | 0x02 | 0x08 | 0x10 | 0x20, arena);
    rc_array_bytes_push(bytes, (uint8_t)(count - 1), arena);
    for (uint32_t i = 0; i < count; i++) {
        rc_array_bytes_push(bytes, i == 0 ? 0 : 1, arena);
    }
}


// Append a glyph of two contours: one off-curve point at (5, 5), and two on-curve points both at
// (9, 9). Neither has an edge with any extent.
static void put_lone_points(rc_array_bytes *bytes, rc_arena *arena)
{
    static const int32_t positions[] = {5, 9, 9};

    put_glyph_header(bytes, 2, arena);
    put_u16(bytes, 0, arena);
    put_u16(bytes, 2, arena);
    put_u16(bytes, 0, arena);
    rc_array_bytes_push(bytes, 0x00, arena);
    rc_array_bytes_push(bytes, 0x01, arena);
    rc_array_bytes_push(bytes, 0x01, arena);
    put_deltas(bytes, (rc_view_i32) RC_VIEW(positions), arena);
    put_deltas(bytes, (rc_view_i32) RC_VIEW(positions), arena);
}


// Append a component of glyph, its arguments words or bytes as flags say, then the F2Dot14s of
// its linear map.
static void put_component(rc_array_bytes *bytes, uint32_t flags, uint32_t glyph, int32_t first, int32_t second, rc_view_f32 linear,
                          rc_arena *arena)
{
    put_u16(bytes, flags, arena);
    put_u16(bytes, glyph, arena);
    if (flags & WORDS) {
        put_u16(bytes, (uint32_t)first & 0xffff, arena);
        put_u16(bytes, (uint32_t)second & 0xffff, arena);
    }

    if ((flags & WORDS) == 0) {
        rc_array_bytes_push(bytes, (uint8_t)first, arena);
        rc_array_bytes_push(bytes, (uint8_t)second, arena);
    }

    for (uint32_t i = 0; i < linear.num; i++) {
        put_u16(bytes, (uint32_t)(int32_t)(rc_view_f32_get(linear, i) * 16384.0f) & 0xffff, arena);
    }
}


// Append count components, copies of glyph at (0, 0).
// If more_after, more components follow the last.
static void put_copies(rc_array_bytes *bytes, uint32_t glyph, uint32_t count, bool more_after, rc_arena *arena)
{
    for (uint32_t i = 0; i < count; i++) {
        uint32_t more = i + 1 < count || more_after ? MORE : 0;

        put_component(bytes, WORDS | OFFSETS | more, glyph, 0, 0, (rc_view_f32) {0}, arena);
    }
}


// Append a composite of count copies of glyph, each at (0, 0).
static void put_composite_of_copies(rc_array_bytes *bytes, uint32_t glyph, uint32_t count, rc_arena *arena)
{
    put_glyph_header(bytes, -1, arena);
    put_copies(bytes, glyph, count, false, arena);
}


// Append the components of one of the test font's composites placed by offsets and linear maps.
static void put_placed_components(rc_array_bytes *bytes, uint32_t glyph, rc_arena *arena)
{
    static const float mirror[] = {-1.0f, 0.0f, 0.0f, 1.0f};
    static const float half[] = {0.5f};
    static const float negative_half[] = {-0.5f};
    static const float nearly_two[] = {NEARLY_TWO};
    static const float asymmetric[] = {0.5f, 0.25f, -0.75f, 1.5f};
    static const float across_and_up[] = {NEARLY_TWO, 0.5f};

    switch (glyph) {
    case PAIR:
        put_component(bytes, WORDS | OFFSETS | MORE, SQUARE, 200, 0, (rc_view_f32) {0}, arena);
        put_component(bytes, WORDS | OFFSETS | TWO_BY_TWO, SMALL_SQUARE, 500, 0, (rc_view_f32) RC_VIEW(mirror), arena);
        return;
    case NESTED:
        put_component(bytes, WORDS | OFFSETS | SCALE, PAIR, 10, 20, (rc_view_f32) RC_VIEW(half), arena);
        return;
    case SCALED_OFFSET_PAIR:
        put_component(bytes, WORDS | OFFSETS | SCALE | SCALED_OFFSET, SQUARE, 10, 0, (rc_view_f32) RC_VIEW(nearly_two), arena);
        return;
    case MIRROR_SCALED_OFFSET:
        put_component(bytes, WORDS | OFFSETS | SCALE | SCALED_OFFSET, SQUARE, 100, 50, (rc_view_f32) RC_VIEW(negative_half), arena);
        return;
    case BOTH_OFFSET_FLAGS:
        put_component(bytes, WORDS | OFFSETS | SCALE | SCALED_OFFSET | UNSCALED_OFFSET, SQUARE, 10, 0,
                      (rc_view_f32) RC_VIEW(nearly_two), arena);
        return;
    case ASYMMETRIC:
        put_component(bytes, WORDS | OFFSETS | TWO_BY_TWO, SQUARE, 0, 0, (rc_view_f32) RC_VIEW(asymmetric), arena);
        return;
    case XY_SCALED:
        put_component(bytes, WORDS | OFFSETS | XY_SCALE, SQUARE, 3, 4, (rc_view_f32) RC_VIEW(across_and_up), arena);
        return;
    default:
        put_component(bytes, OFFSETS, SQUARE, -5, 7, (rc_view_f32) {0}, arena);
        return;
    }
}


// Append the components of one of the test font's composites placed by matching points.
static void put_matched_components(rc_array_bytes *bytes, uint32_t glyph, rc_arena *arena)
{
    switch (glyph) {
    case MATCHED:
        put_component(bytes, WORDS | OFFSETS | MORE, SQUARE, 0, 0, (rc_view_f32) {0}, arena);
        put_component(bytes, WORDS, SMALL_SQUARE, 2, 0, (rc_view_f32) {0}, arena);
        return;
    case NESTED_MATCH:
        put_component(bytes, WORDS | OFFSETS | MORE, SQUARE, 300, 0, (rc_view_f32) {0}, arena);
        put_component(bytes, WORDS | OFFSETS, MATCHED, 0, 0, (rc_view_f32) {0}, arena);
        return;
    case BYTE_MATCH:
        put_component(bytes, WORDS | OFFSETS | MORE, MANY_POINTS, 0, 0, (rc_view_f32) {0}, arena);
        put_component(bytes, 0, SQUARE, 150, 0, (rc_view_f32) {0}, arena);
        return;
    default:
        put_component(bytes, WORDS | OFFSETS | MORE, SQUARE, 0, 0, (rc_view_f32) {0}, arena);
        put_component(bytes, WORDS, SMALL_SQUARE, 2, 4, (rc_view_f32) {0}, arena);
        return;
    }
}


// True if glyph is placed by matching points.
static bool is_matched(uint32_t glyph)
{
    return glyph == MATCHED || glyph == NESTED_MATCH || glyph == BYTE_MATCH || glyph == BAD_MATCH;
}


// Append the bytes of one of the test font's composites of single components.
static void put_composite(rc_array_bytes *bytes, uint32_t glyph, rc_arena *arena)
{
    put_glyph_header(bytes, -1, arena);
    if (is_matched(glyph)) {
        put_matched_components(bytes, glyph, arena);
        return;
    }

    put_placed_components(bytes, glyph, arena);
}


// Append the bytes of glyph of the test font.
static void put_glyph(rc_array_bytes *bytes, uint32_t glyph, rc_arena *arena)
{
    static const int32_t diamond_xs[] = {50, 100, 50, 0};
    static const int32_t diamond_ys[] = {0, 50, 100, 50};

    switch (glyph) {
    case SQUARE:
        put_square(bytes, 0, 0, 100, 100, arena);
        return;
    case SMALL_SQUARE:
        put_square(bytes, 10, 10, 60, 60, arena);
        return;
    case DIAMOND:
        put_contour(bytes, (rc_view_i32) RC_VIEW(diamond_xs), (rc_view_i32) RC_VIEW(diamond_ys), false, arena);
        return;
    case ITSELF:
        put_composite_of_copies(bytes, ITSELF, 1, arena);
        return;
    case EMPTY:
        return;
    case MOST_PARTS:
        put_composite_of_copies(bytes, SQUARE, 64, arena);
        return;
    case TOO_MANY_PARTS:
        put_composite_of_copies(bytes, SQUARE, 65, arena);
        return;
    case TOO_MUCH_WORK:
        put_composite_of_copies(bytes, TWENTY_EMPTY, 20, arena);
        return;
    case TWENTY_EMPTY:
        put_composite_of_copies(bytes, EMPTY, 20, arena);
        return;
    case MANY_POINTS:
        put_repeated(bytes, 200, arena);
        return;
    case RESTORED:
        put_glyph_header(bytes, -1, arena);
        put_copies(bytes, SQUARE, 40, true, arena);
        put_component(bytes, WORDS | OFFSETS, GLYPH_COUNT + 1, 0, 0, (rc_view_f32) {0}, arena);
        return;
    case LONE_POINTS:
        put_lone_points(bytes, arena);
        return;
    default:
        break;
    }

    if (glyph >= CHAIN && glyph <= CHAIN_END) {
        put_composite_of_copies(bytes, glyph == CHAIN_END ? SQUARE : glyph + 1, 1, arena);
        return;
    }

    put_composite(bytes, glyph, arena);
}


// glyf, and loca pointing into it.
typedef struct glyph_tables {
    rc_array_bytes glyf;
    rc_array_bytes loca;
} glyph_tables;


// Append the location of the glyph that starts at offset in glyf: the offset itself, or its half.
static void put_location(rc_array_bytes *loca, uint32_t offset, bool long_offsets, rc_arena *arena)
{
    if (long_offsets) {
        put_u32(loca, offset, arena);
        return;
    }

    put_u16(loca, offset / 2, arena);
}


// The test font's glyf, and its loca in long or short form.
static glyph_tables glyph_tables_make(bool long_offsets, rc_arena *arena)
{
    rc_array_bytes glyf = {0};
    rc_array_bytes loca = {0};

    for (uint32_t glyph = 0; glyph < GLYPH_COUNT; glyph++) {
        put_location(&loca, glyf.num, long_offsets, arena);
        put_glyph(&glyf, glyph, arena);
        if (glyf.num % 2 != 0) {
            rc_array_bytes_push(&glyf, 0, arena);
        }
    }

    put_location(&loca, glyf.num, long_offsets, arena);
    return (glyph_tables) {.glyf = glyf, .loca = loca};
}


// How a test font is built.
typedef struct font_desc {
    uint32_t version;
    uint32_t platform;
    uint32_t encoding;
    uint32_t cmap_format;
    uint32_t first_codepoint;
    uint32_t left_out_tag;    // a table to leave out, or 0
    bool short_offsets;       // loca as 16-bit halves of the offsets
} font_desc;


// A format 12 cmap subtable: one group from first, mapping four more codepoints than there are
// glyphs, which the reader must refuse.
static void put_cmap_12(rc_array_bytes *cmap, uint32_t first, rc_arena *arena)
{
    put_u16(cmap, 12, arena);
    put_u16(cmap, 0, arena);
    put_u32(cmap, 28, arena);
    put_u32(cmap, 0, arena);
    put_u32(cmap, 1, arena);
    put_u32(cmap, first, arena);
    put_u32(cmap, first + GLYPH_COUNT + 3, arena);
    put_u32(cmap, 0, arena);
}


// A format 4 cmap subtable of three segments: the glyphs from first, by a delta; U+3000 to U+3002
// through a glyph array, whose middle entry is 0 and whose delta of -1 wraps; and U+FFFF, last.
static void put_cmap_4(rc_array_bytes *cmap, uint32_t first, rc_arena *arena)
{
    static const uint32_t header[] = {4, 46, 0, 6, 4, 1, 2};
    uint32_t segments[][4] = {
        {first + GLYPH_COUNT - 1, first, (0x10000 - first) & 0xffff, 0},
        {0x3002, 0x3000, 0xffff, 4},
        {0xffff, 0xffff, 1, 0}
    };

    for (uint32_t i = 0; i < RC_COUNT(header); i++) {
        put_u16(cmap, header[i], arena);
    }

    for (uint32_t field = 0; field < 4; field++) {
        for (uint32_t segment = 0; segment < 3; segment++) {
            put_u16(cmap, segments[segment][field], arena);
        }

        if (field == 0) {
            put_u16(cmap, 0, arena);
        }
    }

    put_u16(cmap, SMALL_SQUARE + 1, arena);
    put_u16(cmap, 0, arena);
    put_u16(cmap, DIAMOND + 1, arena);
}


// The test font's cmap: one encoding record and its subtable.
static rc_array_bytes cmap_table(font_desc desc, rc_arena *arena)
{
    rc_array_bytes cmap = {0};

    put_u16(&cmap, 0, arena);
    put_u16(&cmap, 1, arena);
    put_u16(&cmap, desc.platform, arena);
    put_u16(&cmap, desc.encoding, arena);
    put_u32(&cmap, 12, arena);
    if (desc.cmap_format == 12) {
        put_cmap_12(&cmap, desc.first_codepoint, arena);
        return cmap;
    }

    put_cmap_4(&cmap, desc.first_codepoint, arena);
    return cmap;
}


// The test font's head: 1000 units per em, and loca's form.
static rc_array_bytes head_table(bool short_offsets, rc_arena *arena)
{
    rc_array_bytes head = {0};

    put_u32(&head, 0x00010000, arena);
    put_u32(&head, 0, arena);
    put_u32(&head, 0, arena);
    put_u32(&head, 0x5f0f3cf5, arena);
    put_u16(&head, 0, arena);
    put_u16(&head, 1000, arena);
    while (head.num < 50) {
        put_u16(&head, 0, arena);
    }

    put_u16(&head, short_offsets ? 0 : 1, arena);
    put_u16(&head, 0, arena);
    return head;
}


// The test font's hhea: ascent 800, descent -200, line gap 90, and all but the last two glyphs
// with advances of their own.
static rc_array_bytes hhea_table(rc_arena *arena)
{
    rc_array_bytes hhea = {0};

    put_u32(&hhea, 0x00010000, arena);
    put_u16(&hhea, 800, arena);
    put_u16(&hhea, (uint32_t)-200 & 0xffff, arena);
    put_u16(&hhea, 90, arena);
    while (hhea.num < 34) {
        put_u16(&hhea, 0, arena);
    }

    put_u16(&hhea, GLYPH_COUNT - 2, arena);
    return hhea;
}


// The test font's hmtx: advances of 500 + the glyph, the last two sharing the one before them,
// and left side bearings of 0.
static rc_array_bytes hmtx_table(rc_arena *arena)
{
    rc_array_bytes hmtx = {0};

    for (uint32_t glyph = 0; glyph < GLYPH_COUNT; glyph++) {
        if (glyph < GLYPH_COUNT - 2) {
            put_u16(&hmtx, 500 + glyph, arena);
        }

        put_u16(&hmtx, 0, arena);
    }

    return hmtx;
}


// The test font's maxp: its glyph count.
static rc_array_bytes maxp_table(rc_arena *arena)
{
    rc_array_bytes maxp = {0};

    put_u32(&maxp, 0x00005000, arena);
    put_u16(&maxp, GLYPH_COUNT, arena);
    return maxp;
}


// Append the directory for tables, leaving out the one tagged left_out_tag, laying the tables
// one after another, each padded to 4 bytes.
static void put_directory(rc_array_bytes *font, const rc_view_bytes *tables, uint32_t version, uint32_t left_out_tag,
                          rc_arena *arena)
{
    uint32_t kept = left_out_tag == 0 ? TABLE_COUNT : TABLE_COUNT - 1;
    uint32_t offset = 12 + kept * 16;

    put_u32(font, version, arena);
    put_u16(font, kept, arena);
    put_u16(font, 0, arena);
    put_u16(font, 0, arena);
    put_u16(font, 0, arena);
    for (uint32_t i = 0; i < TABLE_COUNT; i++) {
        if (table_tags[i] == left_out_tag) {
            continue;
        }

        put_u32(font, table_tags[i], arena);
        put_u32(font, 0, arena);
        put_u32(font, offset, arena);
        put_u32(font, tables[i].num, arena);
        offset += (tables[i].num + 3) & ~3u;
    }
}


// Append tables, as the directory lays them out.
static void put_tables(rc_array_bytes *font, const rc_view_bytes *tables, uint32_t left_out_tag, rc_arena *arena)
{
    for (uint32_t i = 0; i < TABLE_COUNT; i++) {
        if (table_tags[i] == left_out_tag) {
            continue;
        }

        rc_array_bytes_append(font, tables[i], arena);
        while (font->num % 4 != 0) {
            rc_array_bytes_push(font, 0, arena);
        }
    }
}


// The test font, assembled in arena from tables built in scratch.
static rc_view_bytes build_font(font_desc desc, rc_arena *arena, rc_arena scratch)
{
    glyph_tables glyphs = glyph_tables_make(!desc.short_offsets, &scratch);
    rc_view_bytes tables[TABLE_COUNT] = {
        cmap_table(desc, &scratch).view,
        glyphs.glyf.view,
        head_table(desc.short_offsets, &scratch).view,
        hhea_table(&scratch).view,
        hmtx_table(&scratch).view,
        glyphs.loca.view,
        maxp_table(&scratch).view
    };
    rc_array_bytes font = {0};

    put_directory(&font, tables, desc.version, desc.left_out_tag, arena);
    put_tables(&font, tables, desc.left_out_tag, arena);
    return font.view;
}


// The usual test font, but for version and the table left out.
static font_desc usual_but(uint32_t version, uint32_t left_out_tag)
{
    return (font_desc) {
        .version = version,
        .platform = 3,
        .encoding = 1,
        .cmap_format = 4,
        .first_codepoint = 'A',
        .left_out_tag = left_out_tag
    };
}


// The usual test font: TrueType, Windows Unicode BMP, format 4, 'A' on, long offsets.
static font_desc usual(void)
{
    return usual_but(VERSION_TRUETYPE, 0);
}


// The test font built from desc, parsed.
static rc_ttf test_font_from(font_desc desc, rc_arena *arena, rc_arena scratch)
{
    rc_ttf_result parsed = rc_ttf_parse(build_font(desc, arena, scratch));

    RC_CHECK(parsed.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
    return parsed.ttf;
}


// The usual test font, parsed.
static rc_ttf test_font(rc_arena *arena, rc_arena scratch)
{
    return test_font_from(usual(), arena, scratch);
}


// The parts of glyph, which must be readable.
static rc_view_ttf_part parts_of(const rc_ttf *ttf, uint32_t glyph, rc_arena *arena, rc_arena scratch)
{
    rc_ttf_parts_result parts = rc_ttf_parts(ttf, glyph, arena, scratch);

    RC_CHECK(parts.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
    return parts.parts;
}


// True if glyph has one part, part_glyph under expected.
static bool is_one_part(const rc_ttf *ttf, uint32_t glyph, uint32_t part_glyph, rc_mat23f expected, rc_arena *arena, rc_arena scratch)
{
    rc_view_ttf_part parts = parts_of(ttf, glyph, arena, scratch);

    if (parts.num != 1 || rc_view_ttf_part_get(parts, 0).glyph != part_glyph) {
        return false;
    }

    return is_same_transform(rc_view_ttf_part_get(parts, 0).transform, expected);
}


// The outline of glyph under the identity, which must be readable.
static rc_view_ttf_edge outline_of(const rc_ttf *ttf, uint32_t glyph, rc_arena *arena, rc_arena scratch)
{
    rc_ttf_outline_result outline = rc_ttf_outline(ttf, glyph, rc_mat23f_make_identity(), arena, scratch);

    RC_CHECK(outline.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
    return outline.edges;
}


// Read glyph's advance, parts and the outline of each part, whatever errors they give. A broken
// font must give errors, never trap.
static void read_glyph(const rc_ttf *ttf, uint32_t glyph, rc_arena *arena, rc_arena scratch)
{
    rc_arena_mark mark = rc_arena_save(arena);
    rc_ttf_parts_result parts = rc_ttf_parts(ttf, glyph, arena, scratch);

    (void)rc_ttf_advance(ttf, glyph);
    for (uint32_t i = 0; i < parts.parts.num; i++) {
        rc_ttf_part part = rc_view_ttf_part_get(parts.parts, i);

        (void)rc_ttf_outline(ttf, part.glyph, part.transform, arena, scratch);
    }

    (void)rc_ttf_outline(ttf, glyph, rc_mat23f_make_identity(), arena, scratch);
    rc_arena_restore(arena, mark);
}


// Read everything of a font up to glyph_limit: codepoints from 0 to 0x2fff and beyond the BMP,
// and every glyph below the limit.
static void read_everything(const rc_ttf *ttf, uint32_t glyph_limit, rc_arena *arena, rc_arena scratch)
{
    for (uint32_t codepoint = 0; codepoint < 0x3000; codepoint += 7) {
        RC_CHECK(rc_ttf_glyph(ttf, codepoint), <, ttf->glyph_count);
    }

    RC_CHECK(rc_ttf_glyph(ttf, 0x10ffff), <, ttf->glyph_count);
    for (uint32_t glyph = 0; glyph < ttf->glyph_count && glyph < glyph_limit; glyph++) {
        read_glyph(ttf, glyph, arena, scratch);
    }
}


// The glyph whose bytes hold the byte at at in font, or 0 if none does. Roboto's loca is long.
static uint32_t glyph_holding(const rc_ttf *ttf, rc_view_bytes font, uint32_t at)
{
    uint32_t glyf_at = (uint32_t)(ttf->glyf.data - font.data);

    for (uint32_t glyph = 0; glyph < ttf->glyph_count; glyph++) {
        uint32_t start = read_u32(ttf->loca, glyph * 4) + glyf_at;
        uint32_t end = read_u32(ttf->loca, glyph * 4 + 4) + glyf_at;

        if (start <= at && at < end) {
            return glyph;
        }
    }

    return 0;
}


// ---- Roboto ----

RC_TEST_STEP(ttf, roboto_parses, fix)
{
    rc_ttf ttf = roboto(&fix->arena);

    RC_CHECK(ttf.units_per_em, ==, 2048);
    RC_CHECK(ttf.ascent, ==, 1900);
    RC_CHECK(ttf.descent, ==, -500);
    RC_CHECK(ttf.line_gap, ==, 0);
    RC_CHECK(ttf.glyph_count, ==, 3359u);
    RC_CHECK(ttf.metric_count, ==, 3358u);
    RC_CHECK(ttf.cmap_format, ==, 12);
    RC_CHECK_TRUE(ttf.long_offsets);
}


RC_TEST_STEP(ttf, roboto_maps_codepoints, fix)
{
    rc_ttf ttf = roboto(&fix->arena);

    RC_CHECK(rc_ttf_glyph(&ttf, 'A'), ==, 38u);
    RC_CHECK(rc_ttf_glyph(&ttf, 'o'), ==, 84u);
    RC_CHECK(rc_ttf_glyph(&ttf, ' '), ==, 5u);
    RC_CHECK(rc_ttf_glyph(&ttf, 0xe9), ==, 2289u);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x20ac), ==, 1231u);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x131), ==, 142u);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x1f600), ==, 0u);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x10ffff), ==, 0u);
    RC_CHECK(rc_ttf_glyph(&ttf, UINT32_MAX), ==, 0u);
}


RC_TEST_STEP(ttf, roboto_advances, fix)
{
    rc_ttf ttf = roboto(&fix->arena);

    RC_CHECK(rc_ttf_advance(&ttf, 38), ==, 1336);
    RC_CHECK(rc_ttf_advance(&ttf, 5), ==, 508);
    RC_CHECK(rc_ttf_advance(&ttf, 2289), ==, 1086);
    RC_CHECK(rc_ttf_advance(&ttf, 3358), ==, rc_ttf_advance(&ttf, 3357));
}


RC_TEST_STEP(ttf, a_simple_glyph_is_its_own_part, fix)
{
    rc_ttf ttf = roboto(&fix->arena);

    RC_CHECK_TRUE(is_one_part(&ttf, 38, 38, rc_mat23f_make_identity(), &fix->arena, fix->scratch));
}


// Glyph 11's left side bearing is 101 but its left edge is 102, so it moves 1 left, as FreeType
// and HarfBuzz move it.
RC_TEST_STEP(ttf, a_glyph_sits_at_its_left_side_bearing, fix)
{
    rc_ttf ttf = roboto(&fix->arena);

    RC_CHECK_TRUE(is_one_part(&ttf, 11, 11, move(-1, 0), &fix->arena, fix->scratch));
}


RC_TEST_STEP(ttf, a_space_has_no_parts_or_edges, fix)
{
    rc_ttf ttf = roboto(&fix->arena);

    RC_CHECK(parts_of(&ttf, 5, &fix->arena, fix->scratch).num, ==, 0u);
    RC_CHECK(outline_of(&ttf, 5, &fix->arena, fix->scratch).num, ==, 0u);
}


// e with an acute accent is e, and the accent moved right.
RC_TEST_STEP(ttf, an_accented_letter_is_its_letter_and_accent, fix)
{
    rc_ttf ttf = roboto(&fix->arena);
    rc_view_ttf_part parts = parts_of(&ttf, 2289, &fix->arena, fix->scratch);

    RC_CHECK(parts.num, ==, 2u);
    RC_CHECK(rc_view_ttf_part_get(parts, 0).glyph, ==, 74u);
    RC_CHECK_TRUE(is_same_transform(rc_view_ttf_part_get(parts, 0).transform, rc_mat23f_make_identity()));
    RC_CHECK(rc_view_ttf_part_get(parts, 1).glyph, ==, 118u);
    RC_CHECK_TRUE(is_same_transform(rc_view_ttf_part_get(parts, 1).transform, move(340, 0)));
}


// The en dash is another dash stretched by 19661/16384 across, at (-40, 0), and moved 1 more left
// by its left side bearing; the combining comma above is a comma turned upside down.
RC_TEST_STEP(ttf, scaled_and_turned_components, fix)
{
    rc_ttf ttf = roboto(&fix->arena);
    rc_mat23f stretched = transform(19661.0f / 16384.0f, 0, 0, 1, -41, 0);

    RC_CHECK_TRUE(is_one_part(&ttf, rc_ttf_glyph(&ttf, 0x2013), 1338, stretched, &fix->arena, fix->scratch));
    RC_CHECK_TRUE(is_one_part(&ttf, rc_ttf_glyph(&ttf, 0x313), 451, transform(-1, 0, 0, -1, -1125, 2558), &fix->arena, fix->scratch));
}


// A simple glyph's points are its header's box, which Roboto computes exactly.
RC_TEST_STEP(ttf, an_outline_bounds_its_points, fix)
{
    rc_ttf ttf = roboto(&fix->arena);
    rc_ttf_outline_result a = rc_ttf_outline(&ttf, 38, rc_mat23f_make_identity(), &fix->arena, fix->scratch);
    rc_ttf_outline_result o = rc_ttf_outline(&ttf, 84, rc_mat23f_make_identity(), &fix->arena, fix->scratch);

    RC_CHECK_TRUE(rc_box2f_is_equal(a.bounds, rc_box2f_make(rc_vec2f_make(29, 0), rc_vec2f_make(1310, 1456))));
    RC_CHECK_TRUE(rc_box2f_is_equal(o.bounds, rc_box2f_make(rc_vec2f_make(92, -20), rc_vec2f_make(1077, 1102))));
    RC_CHECK(contour_count(a.edges), ==, 2u);
    RC_CHECK(contour_count(o.edges), ==, 2u);
}


// Every glyph Latin-1 maps to reads, and every outline closes.
RC_TEST_STEP(ttf, latin_1_outlines_close, fix)
{
    rc_ttf ttf = roboto(&fix->arena);
    rc_arena_mark loaded = rc_arena_save(&fix->arena);

    for (uint32_t codepoint = 0x20; codepoint < 0x100; codepoint++) {
        rc_view_ttf_part parts = parts_of(&ttf, rc_ttf_glyph(&ttf, codepoint), &fix->arena, fix->scratch);

        for (uint32_t i = 0; i < parts.num; i++) {
            rc_ttf_part part = rc_view_ttf_part_get(parts, i);
            rc_ttf_outline_result outline = rc_ttf_outline(&ttf, part.glyph, part.transform, &fix->arena, fix->scratch);

            RC_CHECK(outline.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
            RC_CHECK_TRUE(is_closed(outline.edges));
        }

        rc_arena_restore(&fix->arena, loaded);
    }
}


// An outline under a transform is the transform of the outline.
RC_TEST_STEP(ttf, an_outline_follows_its_transform, fix)
{
    rc_ttf ttf = roboto(&fix->arena);
    rc_mat23f flip = transform(0.5f, 0, 0, -0.5f, 3, 1000);
    rc_view_ttf_edge plain = outline_of(&ttf, 84, &fix->arena, fix->scratch);
    rc_ttf_outline_result moved = rc_ttf_outline(&ttf, 84, flip, &fix->arena, fix->scratch);

    RC_CHECK(moved.edges.num, ==, plain.num);
    for (uint32_t i = 0; i < plain.num; i++) {
        rc_ttf_edge before = rc_view_ttf_edge_get(plain, i);
        rc_ttf_edge after = rc_view_ttf_edge_get(moved.edges, i);

        RC_CHECK_TRUE(rc_vec2f_is_equal(after.start, rc_mat23f_vec2f_mul(flip, before.start)));
        RC_CHECK_TRUE(rc_vec2f_is_equal(after.end, rc_mat23f_vec2f_mul(flip, before.end)));
        RC_CHECK(after.curved, ==, before.curved);
    }
}


// ---- assembled fonts: mapping ----

RC_TEST_STEP(ttf, an_assembled_font_parses, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK(ttf.units_per_em, ==, 1000);
    RC_CHECK(ttf.ascent, ==, 800);
    RC_CHECK(ttf.descent, ==, -200);
    RC_CHECK(ttf.line_gap, ==, 90);
    RC_CHECK(ttf.glyph_count, ==, (uint32_t)GLYPH_COUNT);
    RC_CHECK(ttf.cmap_format, ==, 4);
    RC_CHECK(rc_ttf_advance(&ttf, PAIR), ==, 500 + PAIR);
    RC_CHECK(rc_ttf_advance(&ttf, GLYPH_COUNT - 1), ==, 500 + GLYPH_COUNT - 3);
}


RC_TEST_STEP(ttf, format_4_maps_by_delta, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK(rc_ttf_glyph(&ttf, 'A' + DIAMOND), ==, (uint32_t)DIAMOND);
    RC_CHECK(rc_ttf_glyph(&ttf, 'A' + GLYPH_COUNT - 1), ==, (uint32_t)GLYPH_COUNT - 1);
    RC_CHECK(rc_ttf_glyph(&ttf, 'A' - 1), ==, 0u);
    RC_CHECK(rc_ttf_glyph(&ttf, 'A' + GLYPH_COUNT), ==, 0u);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x10041), ==, 0u);
}


// The array gives each glyph plus 1, and the delta of -1 wraps it back; its 0 stays 0.
RC_TEST_STEP(ttf, format_4_maps_through_a_glyph_array, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK(rc_ttf_glyph(&ttf, 0x3000), ==, (uint32_t)SMALL_SQUARE);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x3001), ==, 0u);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x3002), ==, (uint32_t)DIAMOND);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x2fff), ==, 0u);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x3003), ==, 0u);
}


// Format 12 reaches past the BMP. Its group runs four codepoints past the glyphs, which map to 0.
RC_TEST_STEP(ttf, format_12_reaches_past_the_bmp, fix)
{
    font_desc desc = {.version = VERSION_APPLE, .platform = 3, .encoding = 10, .cmap_format = 12, .first_codepoint = 0x1f600};
    rc_ttf ttf = test_font_from(desc, &fix->arena, fix->scratch);

    RC_CHECK(ttf.cmap_format, ==, 12);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x1f600 + PAIR), ==, (uint32_t)PAIR);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x1f5ff), ==, 0u);
    RC_CHECK(rc_ttf_glyph(&ttf, 0x1f600 + GLYPH_COUNT), ==, 0u);
}


RC_TEST_STEP(ttf, a_unicode_platform_cmap_reads, fix)
{
    font_desc desc = {.version = VERSION_TRUETYPE, .platform = 0, .encoding = 3, .cmap_format = 4, .first_codepoint = 'A'};
    rc_ttf ttf = test_font_from(desc, &fix->arena, fix->scratch);

    RC_CHECK(rc_ttf_glyph(&ttf, 'A' + PAIR), ==, (uint32_t)PAIR);
}


RC_TEST_STEP(ttf, short_offsets_read_the_same, fix)
{
    font_desc desc = {
        .version = VERSION_TRUETYPE,
        .platform = 3,
        .encoding = 1,
        .cmap_format = 4,
        .first_codepoint = 'A',
        .short_offsets = true
    };
    rc_ttf ttf = test_font_from(desc, &fix->arena, fix->scratch);

    RC_CHECK_FALSE(ttf.long_offsets);
    RC_CHECK(outline_of(&ttf, DIAMOND, &fix->arena, fix->scratch).num, ==, 4u);
    RC_CHECK(parts_of(&ttf, NESTED, &fix->arena, fix->scratch).num, ==, 2u);
}


// ---- assembled fonts: outlines ----

RC_TEST_STEP(ttf, a_square_is_four_lines, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_view_ttf_edge edges = outline_of(&ttf, SQUARE, &fix->arena, fix->scratch);

    RC_CHECK(edges.num, ==, 4u);
    RC_CHECK_TRUE(is_closed(edges));
    RC_CHECK_FALSE(rc_view_ttf_edge_get(edges, 0).curved);
    RC_CHECK_TRUE(rc_vec2f_is_equal(rc_view_ttf_edge_get(edges, 0).start, rc_vec2f_make(0, 0)));
    RC_CHECK_TRUE(rc_vec2f_is_equal(rc_view_ttf_edge_get(edges, 0).end, rc_vec2f_make(100, 0)));
}


RC_TEST_STEP(ttf, a_contour_with_no_on_curve_point_is_all_curves, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_view_ttf_edge edges = outline_of(&ttf, DIAMOND, &fix->arena, fix->scratch);
    rc_ttf_edge first = rc_view_ttf_edge_get(edges, 0);

    RC_CHECK(edges.num, ==, 4u);
    RC_CHECK_TRUE(is_closed(edges));
    RC_CHECK_TRUE(rc_vec2f_is_equal(first.start, rc_vec2f_make(25, 25)));
    RC_CHECK_TRUE(rc_vec2f_is_equal(first.control, rc_vec2f_make(50, 0)));
    RC_CHECK_TRUE(rc_vec2f_is_equal(first.end, rc_vec2f_make(75, 25)));
    for (uint32_t i = 0; i < edges.num; i++) {
        RC_CHECK_TRUE(rc_view_ttf_edge_get(edges, i).curved);
    }
}


// One flag, repeated for every point, makes 200 points a unit apart, which close back to the
// start as one long line.
RC_TEST_STEP(ttf, a_repeated_flag_covers_its_points, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_ttf_outline_result outline = rc_ttf_outline(&ttf, MANY_POINTS, rc_mat23f_make_identity(), &fix->arena, fix->scratch);

    RC_CHECK(outline.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
    RC_CHECK(outline.edges.num, ==, 200u);
    RC_CHECK_TRUE(rc_box2f_is_equal(outline.bounds, rc_box2f_make(rc_vec2f_make(0, 0), rc_vec2f_make(199, 0))));
}


RC_TEST_STEP(ttf, points_with_no_extent_make_no_edges, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK(outline_of(&ttf, LONE_POINTS, &fix->arena, fix->scratch).num, ==, 0u);
}


RC_TEST_STEP(ttf, a_composite_has_no_outline_of_its_own, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_ttf_outline_result outline = rc_ttf_outline(&ttf, PAIR, rc_mat23f_make_identity(), &fix->arena, fix->scratch);

    RC_CHECK(outline.error, ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
}


// The usual test font, with glyph cut to its first length bytes in its loca, which is long, then
// parsed into arena.
static rc_ttf test_font_cut(uint32_t glyph, uint32_t length, rc_arena *arena, rc_arena scratch)
{
    rc_view_bytes font = build_font(usual(), arena, scratch);
    rc_array_bytes copy = rc_array_bytes_from_view(font, 0, arena);
    uint32_t loca_at = table_at(font, TAG_LOCA);
    rc_ttf_result parsed = rc_ttf_parse(with_u32(&copy, loca_at + (glyph + 1) * 4, read_u32(font, loca_at + glyph * 4) + length));

    RC_CHECK(parsed.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
    return parsed.ttf;
}


// The error reading the outline of glyph, cut to its first length bytes.
static uint8_t outline_error_cut(uint32_t glyph, uint32_t length, rc_arena *arena, rc_arena scratch)
{
    rc_ttf ttf = test_font_cut(glyph, length, arena, scratch);

    return rc_ttf_outline(&ttf, glyph, rc_mat23f_make_identity(), arena, scratch).error;
}


// The error reading the outline of glyph, with the big-endian uint16 at offset into its bytes set
// to value.
static uint8_t outline_error_with(uint32_t glyph, uint32_t offset, uint32_t value, rc_arena *arena, rc_arena scratch)
{
    rc_view_bytes font = build_font(usual(), arena, scratch);
    rc_array_bytes copy = rc_array_bytes_from_view(font, 0, arena);
    uint32_t glyph_at = table_at(font, TAG_GLYF) + read_u32(font, table_at(font, TAG_LOCA) + glyph * 4);
    rc_ttf_result parsed = rc_ttf_parse(with_u16(&copy, glyph_at + offset, value));

    RC_CHECK(parsed.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
    return rc_ttf_outline(&parsed.ttf, glyph, rc_mat23f_make_identity(), arena, scratch).error;
}


// The square takes 34 bytes: a 10-byte header, its one contour's end, the size of its
// instructions, which is 0, 4 flags, then 4 xs and 4 ys as words. Cut anywhere short of that, it
// is an error.
RC_TEST_STEP(ttf, a_simple_glyph_cut_short_is_an_error, fix)
{
    RC_CHECK(outline_error_cut(SQUARE, 11, &fix->arena, fix->scratch), ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
    RC_CHECK(outline_error_cut(SQUARE, 13, &fix->arena, fix->scratch), ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
    RC_CHECK(outline_error_cut(SQUARE, 17, &fix->arena, fix->scratch), ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
    RC_CHECK(outline_error_cut(SQUARE, 25, &fix->arena, fix->scratch), ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
    RC_CHECK(outline_error_cut(SQUARE, 33, &fix->arena, fix->scratch), ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
}


// Cut to exactly its 34 bytes, the square's last y is the glyph's last byte.
RC_TEST_STEP(ttf, a_simple_glyph_can_fill_its_bytes_exactly, fix)
{
    rc_ttf ttf = test_font_cut(SQUARE, 34, &fix->arena, fix->scratch);
    rc_view_ttf_edge edges = outline_of(&ttf, SQUARE, &fix->arena, fix->scratch);

    RC_CHECK(edges.num, ==, 4u);
    RC_CHECK_TRUE(rc_vec2f_is_equal(rc_view_ttf_edge_get(edges, 2).end, rc_vec2f_make(0, 100)));
}


// The lone points glyph's two contours end at points 0 and 2. Ends that stay put or fall are an
// error.
RC_TEST_STEP(ttf, contour_ends_must_rise, fix)
{
    RC_CHECK(outline_error_with(LONE_POINTS, 12, 0, &fix->arena, fix->scratch), ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
    RC_CHECK(outline_error_with(LONE_POINTS, 10, 1, &fix->arena, fix->scratch), ==, (uint8_t)RC_TTF_ERROR_NONE);
    RC_CHECK(outline_error_with(LONE_POINTS, 10, 2, &fix->arena, fix->scratch), ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
    RC_CHECK(outline_error_with(LONE_POINTS, 10, 3, &fix->arena, fix->scratch), ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
}


// ---- assembled fonts: composites ----

RC_TEST_STEP(ttf, a_component_can_be_mirrored, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_view_ttf_part parts = parts_of(&ttf, PAIR, &fix->arena, fix->scratch);

    RC_CHECK(parts.num, ==, 2u);
    RC_CHECK_TRUE(is_same_transform(rc_view_ttf_part_get(parts, 0).transform, move(200, 0)));
    RC_CHECK_TRUE(is_same_transform(rc_view_ttf_part_get(parts, 1).transform, transform(-1, 0, 0, 1, 500, 0)));
}


// The two by two's entries go in column by column: x scale, scale01, scale10, y scale.
RC_TEST_STEP(ttf, a_two_by_two_keeps_its_order, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK_TRUE(is_one_part(&ttf, ASYMMETRIC, SQUARE, transform(0.5f, 0.25f, -0.75f, 1.5f, 0, 0), &fix->arena, fix->scratch));
}


RC_TEST_STEP(ttf, an_xy_scale_and_byte_offsets, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK_TRUE(is_one_part(&ttf, XY_SCALED, SQUARE, transform(NEARLY_TWO, 0, 0, 0.5f, 3, 4), &fix->arena, fix->scratch));
    RC_CHECK_TRUE(is_one_part(&ttf, BYTE_OFFSETS, SQUARE, move(-5, 7), &fix->arena, fix->scratch));
}


// Each part's transform is the outer one, then its own.
RC_TEST_STEP(ttf, nested_composites_combine_their_transforms, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_view_ttf_part parts = parts_of(&ttf, NESTED, &fix->arena, fix->scratch);

    RC_CHECK(parts.num, ==, 2u);
    RC_CHECK(rc_view_ttf_part_get(parts, 0).glyph, ==, (uint32_t)SQUARE);
    RC_CHECK_TRUE(is_same_transform(rc_view_ttf_part_get(parts, 0).transform, transform(0.5f, 0, 0, 0.5f, 110, 20)));
    RC_CHECK(rc_view_ttf_part_get(parts, 1).glyph, ==, (uint32_t)SMALL_SQUARE);
    RC_CHECK_TRUE(is_same_transform(rc_view_ttf_part_get(parts, 1).transform, transform(-0.5f, 0, 0, 0.5f, 260, 20)));
}


// A scaled offset is scaled by how far the map stretches each axis, never mirrored, and the
// unscaled flag wins when both are set.
RC_TEST_STEP(ttf, a_scaled_offset_is_scaled_not_turned, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_mat23f doubled = transform(NEARLY_TWO, 0, 0, NEARLY_TWO, 10 * NEARLY_TWO, 0);

    RC_CHECK_TRUE(is_one_part(&ttf, SCALED_OFFSET_PAIR, SQUARE, doubled, &fix->arena, fix->scratch));
    RC_CHECK_TRUE(is_one_part(&ttf, MIRROR_SCALED_OFFSET, SQUARE, transform(-0.5f, 0, 0, -0.5f, 50, 25), &fix->arena, fix->scratch));
    RC_CHECK_TRUE(is_one_part(&ttf, BOTH_OFFSET_FLAGS, SQUARE, transform(NEARLY_TWO, 0, 0, NEARLY_TWO, 10, 0), &fix->arena, fix->scratch));
}


// The small square's point 0, at (10, 10), lands on the square's point 2, at (100, 100).
RC_TEST_STEP(ttf, a_component_can_be_placed_by_matching_points, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_view_ttf_part parts = parts_of(&ttf, MATCHED, &fix->arena, fix->scratch);

    RC_CHECK(parts.num, ==, 2u);
    RC_CHECK_TRUE(is_same_transform(rc_view_ttf_part_get(parts, 1).transform, move(90, 90)));
}


// Inside NESTED_MATCH, MATCHED counts points among its own parts, not the square before it.
RC_TEST_STEP(ttf, a_nested_composite_matches_among_its_own_parts, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_view_ttf_part parts = parts_of(&ttf, NESTED_MATCH, &fix->arena, fix->scratch);

    RC_CHECK(parts.num, ==, 3u);
    RC_CHECK_TRUE(is_same_transform(rc_view_ttf_part_get(parts, 0).transform, move(300, 0)));
    RC_CHECK_TRUE(is_same_transform(rc_view_ttf_part_get(parts, 2).transform, move(90, 90)));
}


// Point 150 is a byte read unsigned; signed, it would be -106.
RC_TEST_STEP(ttf, a_point_past_127_matches, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_view_ttf_part parts = parts_of(&ttf, BYTE_MATCH, &fix->arena, fix->scratch);

    RC_CHECK(parts.num, ==, 2u);
    RC_CHECK_TRUE(is_same_transform(rc_view_ttf_part_get(parts, 1).transform, move(150, 0)));
}


RC_TEST_STEP(ttf, matching_a_point_that_isnt_there_is_an_error, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK(rc_ttf_parts(&ttf, BAD_MATCH, &fix->arena, fix->scratch).error, ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
}


// ---- assembled fonts: limits ----

RC_TEST_STEP(ttf, a_composite_of_itself_is_an_error, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK(rc_ttf_parts(&ttf, ITSELF, &fix->arena, fix->scratch).error, ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
}


// The chain from CHAIN + 1 is eight composites deep, which is allowed; from CHAIN, nine.
RC_TEST_STEP(ttf, composites_nest_eight_deep, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK(parts_of(&ttf, CHAIN + 1, &fix->arena, fix->scratch).num, ==, 1u);
    RC_CHECK(rc_ttf_parts(&ttf, CHAIN, &fix->arena, fix->scratch).error, ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
}


RC_TEST_STEP(ttf, a_composite_flattens_to_at_most_64_parts, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK(parts_of(&ttf, MOST_PARTS, &fix->arena, fix->scratch).num, ==, 64u);
    RC_CHECK(rc_ttf_parts(&ttf, TOO_MANY_PARTS, &fix->arena, fix->scratch).error, ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
}


// Components that come to nothing still count, so a composite can't make endless work.
RC_TEST_STEP(ttf, flattening_reads_at_most_256_components, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);

    RC_CHECK(parts_of(&ttf, TWENTY_EMPTY, &fix->arena, fix->scratch).num, ==, 0u);
    RC_CHECK(rc_ttf_parts(&ttf, TOO_MUCH_WORK, &fix->arena, fix->scratch).error, ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
}


// 40 parts are taken before the bad glyph is reached, and all are given back.
RC_TEST_STEP(ttf, an_error_leaves_the_arena_as_it_was, fix)
{
    rc_ttf ttf = test_font(&fix->arena, fix->scratch);
    rc_arena_mark before = rc_arena_save(&fix->arena);
    rc_ttf_parts_result parts = rc_ttf_parts(&ttf, RESTORED, &fix->arena, fix->scratch);
    rc_arena_mark after = rc_arena_save(&fix->arena);

    RC_CHECK(parts.error, ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
    RC_CHECK(parts.parts.num, ==, 0u);
    RC_CHECK(after.chunk, ==, before.chunk);
    RC_CHECK(after.top, ==, before.top);
}


// ---- errors ----

RC_TEST_STEP(ttf, what_is_not_truetype, fix)
{
    static const uint8_t nothing[] = {0};
    rc_view_bytes cff = build_font(usual_but(VERSION_CFF, 0), &fix->arena, fix->scratch);

    RC_CHECK(rc_ttf_parse((rc_view_bytes) {0}).error, ==, (uint8_t)RC_TTF_ERROR_NOT_TRUETYPE);
    RC_CHECK(rc_ttf_parse((rc_view_bytes) RC_VIEW(nothing)).error, ==, (uint8_t)RC_TTF_ERROR_NOT_TRUETYPE);
    RC_CHECK(rc_ttf_parse(cff).error, ==, (uint8_t)RC_TTF_ERROR_NOT_TRUETYPE);
}


RC_TEST_STEP(ttf, a_missing_table_is_an_error, fix)
{
    rc_view_bytes no_glyf = build_font(usual_but(VERSION_TRUETYPE, TAG_GLYF), &fix->arena, fix->scratch);
    rc_view_bytes no_hhea = build_font(usual_but(VERSION_TRUETYPE, TAG_HHEA), &fix->arena, fix->scratch);
    rc_view_bytes no_cmap = build_font(usual_but(VERSION_TRUETYPE, TAG_CMAP), &fix->arena, fix->scratch);

    RC_CHECK(rc_ttf_parse(no_glyf).error, ==, (uint8_t)RC_TTF_ERROR_NOT_TRUETYPE);
    RC_CHECK(rc_ttf_parse(no_hhea).error, ==, (uint8_t)RC_TTF_ERROR_BAD_TABLE);
    RC_CHECK(rc_ttf_parse(no_cmap).error, ==, (uint8_t)RC_TTF_ERROR_BAD_TABLE);
}


// Only Macintosh Roman, which isn't Unicode.
RC_TEST_STEP(ttf, a_font_without_unicode_is_an_error, fix)
{
    font_desc roman = {.version = VERSION_TRUETYPE, .platform = 1, .encoding = 0, .cmap_format = 4, .first_codepoint = 'A'};

    RC_CHECK(rc_ttf_parse(build_font(roman, &fix->arena, fix->scratch)).error, ==, (uint8_t)RC_TTF_ERROR_NO_UNICODE);
}


// A directory longer than the data, or a table running past its end.
RC_TEST_STEP(ttf, a_truncated_font_is_an_error, fix)
{
    rc_view_bytes font = build_font(usual(), &fix->arena, fix->scratch);
    rc_array_bytes many_tables = rc_array_bytes_from_view(font, 0, &fix->arena);
    rc_array_bytes long_glyf = rc_array_bytes_from_view(font, 0, &fix->arena);
    rc_view_bytes too_many = with_u16(&many_tables, 4, 0xffff);
    rc_view_bytes too_long = with_u32(&long_glyf, record_at(font, TAG_GLYF) + 12, font.num);

    RC_CHECK(rc_ttf_parse(too_many).error, ==, (uint8_t)RC_TTF_ERROR_TRUNCATED);
    RC_CHECK(rc_ttf_parse(too_long).error, ==, (uint8_t)RC_TTF_ERROR_TRUNCATED);
    RC_CHECK(rc_ttf_parse(rc_view_bytes_first(font, 20)).error, ==, (uint8_t)RC_TTF_ERROR_TRUNCATED);
}


// The font with the big-endian uint16 at offset into the table tagged tag set to value, parsed.
static uint8_t parse_with(rc_view_bytes font, uint32_t tag, uint32_t offset, uint32_t value, rc_arena *arena)
{
    rc_array_bytes copy = rc_array_bytes_from_view(font, 0, arena);

    return rc_ttf_parse(with_u16(&copy, table_at(font, tag) + offset, value)).error;
}


// The font with the table tagged tag cut to length in the directory, parsed.
static uint8_t parse_cut(rc_view_bytes font, uint32_t tag, uint32_t length, rc_arena *arena)
{
    rc_array_bytes copy = rc_array_bytes_from_view(font, 0, arena);

    return rc_ttf_parse(with_u32(&copy, record_at(font, tag) + 12, length)).error;
}


RC_TEST_STEP(ttf, unsound_tables_are_errors, fix)
{
    rc_view_bytes font = build_font(usual(), &fix->arena, fix->scratch);

    RC_CHECK(parse_with(font, TAG_HEAD, 18, 8, &fix->arena), ==, (uint8_t)RC_TTF_ERROR_BAD_TABLE);
    RC_CHECK(parse_with(font, TAG_HEAD, 18, 16385, &fix->arena), ==, (uint8_t)RC_TTF_ERROR_BAD_TABLE);
    RC_CHECK(parse_with(font, TAG_HEAD, 50, 2, &fix->arena), ==, (uint8_t)RC_TTF_ERROR_BAD_TABLE);
    RC_CHECK(parse_with(font, TAG_MAXP, 4, 0, &fix->arena), ==, (uint8_t)RC_TTF_ERROR_BAD_TABLE);
    RC_CHECK(parse_with(font, TAG_HHEA, 34, 0, &fix->arena), ==, (uint8_t)RC_TTF_ERROR_BAD_TABLE);
    RC_CHECK(parse_cut(font, TAG_HMTX, (GLYPH_COUNT - 2) * 4 + 3, &fix->arena), ==, (uint8_t)RC_TTF_ERROR_BAD_TABLE);
    RC_CHECK(parse_cut(font, TAG_LOCA, GLYPH_COUNT * 4, &fix->arena), ==, (uint8_t)RC_TTF_ERROR_BAD_TABLE);
    RC_CHECK(parse_cut(font, TAG_HEAD, 53, &fix->arena), ==, (uint8_t)RC_TTF_ERROR_BAD_TABLE);
}


// hhea gives more glyphs advances of their own than maxp says there are glyphs: the glyph count
// wins, as FreeType lets it.
RC_TEST_STEP(ttf, more_metrics_than_glyphs_are_cut_to_the_glyphs, fix)
{
    rc_view_bytes font = build_font(usual(), &fix->arena, fix->scratch);
    rc_array_bytes copy = rc_array_bytes_from_view(font, 0, &fix->arena);
    rc_ttf_result parsed = rc_ttf_parse(with_u16(&copy, table_at(font, TAG_MAXP) + 4, GLYPH_COUNT - 3));

    RC_CHECK(parsed.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
    RC_CHECK(parsed.ttf.metric_count, ==, (uint32_t)GLYPH_COUNT - 3);
}


// ---- damaged fonts ----

// Every truncation of the assembled font either fails to parse or reads without trapping.
RC_TEST_STEP(ttf, every_truncation_is_safe, fix)
{
    rc_view_bytes font = build_font(usual(), &fix->arena, fix->scratch);

    for (uint32_t size = 0; size < font.num; size++) {
        rc_ttf_result parsed = rc_ttf_parse(rc_view_bytes_first(font, size));

        if (parsed.error == RC_TTF_ERROR_NONE) {
            read_everything(&parsed.ttf, GLYPH_COUNT, &fix->arena, fix->scratch);
        }
    }
}


// Many corruptions of the assembled font: random bytes set to random values.
RC_TEST_STEP(ttf, corruption_is_safe, fix)
{
    rc_view_bytes font = build_font(usual(), &fix->arena, fix->scratch);
    rc_array_bytes copy = rc_array_bytes_from_view(font, 0, &fix->arena);
    rc_random random = rc_random_make(7);

    for (uint32_t trial = 0; trial < 3000; trial++) {
        uint32_t at = rc_random_next(&random) % copy.num;
        uint8_t was = rc_array_bytes_get(&copy, at);
        rc_ttf_result parsed = rc_ttf_parse(with_byte(&copy, at, (uint8_t)rc_random_next(&random)));

        if (parsed.error == RC_TTF_ERROR_NONE) {
            read_everything(&parsed.ttf, GLYPH_COUNT, &fix->arena, fix->scratch);
        }

        rc_array_bytes_set(&copy, at, was);
    }
}


// Roboto, cut short at many places and corrupted in many more. A corruption is read back through
// the glyph whose bytes it lands in, as well as the first few glyphs.
RC_TEST_STEP(ttf, damaged_roboto_is_safe, fix)
{
    rc_view_bytes font = load_roboto(&fix->arena);
    rc_ttf intact = rc_ttf_parse(font).ttf;
    rc_array_bytes copy = rc_array_bytes_from_view(font, 0, &fix->arena);
    rc_random random = rc_random_make(11);

    for (uint32_t trial = 0; trial < 400; trial++) {
        uint32_t at = rc_random_next(&random) % copy.num;
        uint8_t was = rc_array_bytes_get(&copy, at);
        rc_ttf_result cut = rc_ttf_parse(rc_view_bytes_first(font, at));
        rc_ttf_result corrupt = rc_ttf_parse(with_byte(&copy, at, (uint8_t)rc_random_next(&random)));

        if (cut.error == RC_TTF_ERROR_NONE) {
            read_everything(&cut.ttf, 32, &fix->arena, fix->scratch);
        }

        if (corrupt.error == RC_TTF_ERROR_NONE) {
            read_everything(&corrupt.ttf, 32, &fix->arena, fix->scratch);
            read_glyph(&corrupt.ttf, glyph_holding(&intact, font, at) % corrupt.ttf.glyph_count, &fix->arena, fix->scratch);
        }

        rc_array_bytes_set(&copy, at, was);
    }
}
