// test_font.c
//
// Tests for building fonts (richc/font/font.h) from Roboto: lookups across runs and gaps, metrics,
// each rectangle of the atlas against its glyph rasterised alone, composites sharing their parts'
// rectangles or getting their own, packing, malformed glyphs left out, errors leaving the arenas
// as they were, and the atlas left in scratch.

#include "richc/font/font.h"

#include "richc/file.h"
#include "richc/hash.h"
#include "richc/test.h"

#include "font/sdf.h"

// Each test builds fonts in one arena, with another for scratch and a third for the TrueType data.
// All start dirty, so a texel or an entry left unwritten shows.
RC_TEST_GROUP_DATA(font) {
    rc_arena arena;
    rc_arena data;
    rc_arena scratch;
};


// Fill arena with junk, then reset it.
static void dirty(rc_arena *arena)
{
    enum { DIRTY_BYTES = 1 << 20 };

    rc_memset(rc_arena_alloc(arena, DIRTY_BYTES), 0x5a, DIRTY_BYTES);
    rc_arena_reset(arena);
}


RC_TEST_GROUP_INIT(font, fix)
{
    fix->arena = rc_arena_make_default();
    fix->data = rc_arena_make_default();
    fix->scratch = rc_arena_make_default();
    dirty(&fix->arena);
    dirty(&fix->data);
    dirty(&fix->scratch);
}


RC_TEST_GROUP_DEINIT(font, fix)
{
    rc_arena_release(&fix->scratch);
    rc_arena_release(&fix->data);
    rc_arena_release(&fix->arena);
}


// ---- helpers ----

enum {
    // Roboto's glyphs and codepoints the tests look at
    GLYPH_E = 74,
    GLYPH_ACUTE = 118,
    GLYPH_BAR = 1338,          // the en dash draws it 1.2 times as wide
    CODEPOINT_E_ACUTE = 0xe9,
    CODEPOINT_ACUTE = 0xb4,
    CODEPOINT_EN_DASH = 0x2013,
    CODEPOINT_OMEGA = 0x3a9,
    CODEPOINT_OHM = 0x2126,    // the same glyph as omega
    CODEPOINT_THREE_DASHES = 0x2e3b,   // three of a bar, each stretched
    CODEPOINT_TURNED_COMMA = 0x313,    // a comma turned half way round
    CODEPOINT_AT_MOST = 0x2264,        // a part squashed, and one only moved
    CODEPOINT_MIRRORED = 0x2e0d,       // a part flipped left to right

    TAG_CMAP = 0x636d6170,
    TAG_HEAD = 0x68656164
};

// Roboto's bytes, or {0} if they can't be loaded.
static rc_view_bytes load_roboto(rc_arena *arena)
{
    rc_file_load_binary_result loaded = rc_file_load_binary(RC_STR("data/fonts/Roboto-Regular.ttf"), 0, arena);

    return loaded.error == RC_FILE_ERROR_NONE ? loaded.contents.view : (rc_view_bytes) {0};
}


// Roboto, parsed.
static rc_ttf roboto(rc_view_bytes bytes)
{
    rc_ttf_result parsed = rc_ttf_parse(bytes);

    RC_CHECK(parsed.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
    return parsed.ttf;
}


// The font desc asks for, built from bytes, which must work.
static rc_font_result build(rc_view_bytes bytes, rc_font_desc desc, rc_arena *arena, rc_arena scratch)
{
    rc_font_result built = rc_font_make(bytes, &desc, arena, scratch);

    RC_CHECK(built.error, ==, (uint8_t)RC_FONT_ERROR_NONE);
    return built;
}


// A desc for ranges at size.
static rc_font_desc desc_of(rc_view_codepoint_range ranges, float size)
{
    return (rc_font_desc) {.size = size, .codepoints = ranges};
}


// The map from font units to texels at size, y down.
static rc_mat22f flip_at(const rc_ttf *ttf, float size)
{
    float scale = size / (float)ttf->units_per_em;

    return rc_mat22f_make(rc_vec2f_make(scale, 0.0f), rc_vec2f_make(0.0f, -scale));
}


// The hash of image's rows.
static uint32_t hash_image(rc_image image)
{
    uint32_t hash = 0;

    for (int32_t y = 0; y < image.size.y; y++) {
        rc_span_bytes row = rc_image_row(image, y);

        hash = rc_hash_combine(hash, rc_hash_bytes(row.data, row.num));
    }

    return hash;
}


// The hash of font's tables and metrics, field by field, as the struct's padding differs by target.
static uint32_t hash_tables(rc_font font)
{
    float metrics[] = {font.size, font.spread, font.ascent, font.descent, font.line_gap};
    uint32_t hash = rc_hash_bytes(font.runs.data, font.runs.num * (uint32_t)sizeof(rc_font_run));

    hash = rc_hash_combine(hash, rc_hash_bytes(font.glyphs.data, font.glyphs.num * (uint32_t)sizeof(rc_font_glyph)));
    hash = rc_hash_combine(hash, rc_hash_bytes(font.quads.data, font.quads.num * (uint32_t)sizeof(rc_font_quad)));
    hash = rc_hash_combine(hash, rc_hash_bytes(metrics, (uint32_t)sizeof(metrics)));
    hash = rc_hash_combine(hash, rc_hash_bytes(&font.atlas_size, (uint32_t)sizeof(font.atlas_size)));
    return hash;
}


// True if a and b are the same size with the same bytes.
static bool is_same(rc_image a, rc_image b)
{
    if (!rc_vec2i_is_equal(a.size, b.size)) {
        return false;
    }

    for (int32_t y = 0; y < a.size.y; y++) {
        rc_span_bytes row_a = rc_image_row(a, y);
        rc_span_bytes row_b = rc_image_row(b, y);

        if (rc_memcmp(row_a.data, row_b.data, row_a.num) != 0) {
            return false;
        }
    }

    return true;
}


// The only quad of glyph.
static rc_font_quad only_quad(const rc_font *font, uint32_t glyph)
{
    rc_view_font_quad quads = rc_font_quads(font, glyph);

    RC_CHECK(quads.num, ==, 1u);
    return quads.num == 1 ? rc_view_font_quad_get(quads, 0) : (rc_font_quad) {0};
}


// The quad's rectangle of atlas.
static rc_image texels_of(rc_image atlas, rc_font_quad quad)
{
    return rc_image_subimage(atlas, quad.texels);
}


// What a rectangle of the atlas should be: glyph under transform, from font units to texels,
// rasterised alone, and the box it should be drawn in.
typedef struct expected {
    rc_image field;
    rc_box2f box;
} expected;


// The field of glyph under transform, padded by spread to whole texels, and its box.
static expected expected_of(const rc_ttf *ttf, uint32_t glyph, rc_mat23f transform, int32_t spread, rc_arena *arena, rc_arena scratch)
{
    rc_box2f bounds = rc_ttf_outline(ttf, glyph, transform, arena, scratch).bounds;
    rc_vec2f min = rc_vec2f_component_floor(rc_box2f_min(bounds));
    rc_vec2f max = rc_vec2f_component_ceil(rc_box2f_max(bounds));
    rc_vec2f margin = rc_vec2f_make((float)spread, (float)spread);
    rc_vec2f origin = rc_vec2f_sub(min, margin);
    rc_vec2f size = rc_vec2f_add3(rc_vec2f_sub(max, min), margin, margin);
    rc_mat23f moved = rc_mat23f_make(transform.rot, rc_vec2f_sub(transform.trans, origin));
    rc_ttf_outline_result outline = rc_ttf_outline(ttf, glyph, moved, arena, scratch);
    rc_image field = rc_image_make(rc_vec2i_make((int32_t)size.x, (int32_t)size.y), RC_PIXEL_FORMAT_R8, arena);

    rc_sdf_rasterise(field, outline.edges, (float)spread, scratch);
    return (expected) {.field = field, .box = rc_box2f_make_pos_size(origin, size)};
}


// How far glyph, a simple glyph, is moved from the pen as the font places it, in texels.
static rc_vec2f placement_of(const rc_ttf *ttf, uint32_t glyph, rc_mat22f flip, rc_arena *arena, rc_arena scratch)
{
    rc_ttf_parts_result parts = rc_ttf_parts(ttf, glyph, arena, scratch);

    RC_CHECK(parts.parts.num, ==, 1u);
    return parts.parts.num == 1 ? rc_mat22f_vec2f_mul(flip, rc_view_ttf_part_get(parts.parts, 0).transform.trans) : rc_vec2f_make_zero();
}


// True if any quad of font draws from a rectangle holding texel.
static bool is_drawn_from(const rc_font *font, rc_vec2i texel)
{
    for (uint32_t i = 0; i < font->quads.num; i++) {
        if (rc_box2i_contains_point(rc_view_font_quad_get(font->quads, i).texels, texel)) {
            return true;
        }
    }

    return false;
}


// True if every texel of atlas no quad draws from is 0, fully outside.
static bool is_clear_between(const rc_font *font, rc_image atlas)
{
    for (int32_t y = 0; y < atlas.size.y; y++) {
        for (int32_t x = 0; x < atlas.size.x; x++) {
            rc_vec2i texel = rc_vec2i_make(x, y);

            if (rc_image_get(atlas, texel) != 0xff000000u && !is_drawn_from(font, texel)) {
                return false;
            }
        }
    }

    return true;
}


// True if every quad's rectangle is inside the atlas, and each is the same as another's or at
// least gap from it.
static bool are_apart(const rc_font *font, int32_t gap)
{
    rc_box2i atlas = rc_box2i_make_pos_size(rc_vec2i_make_zero(), font->atlas_size);

    for (uint32_t i = 0; i < font->quads.num; i++) {
        rc_box2i a = rc_view_font_quad_get(font->quads, i).texels;
        rc_box2i grown = rc_box2i_make_with_margin(rc_box2i_min(a), rc_box2i_max(a), gap);

        if (!rc_box2i_contains(atlas, a)) {
            return false;
        }

        for (uint32_t j = 0; j < font->quads.num; j++) {
            rc_box2i b = rc_view_font_quad_get(font->quads, j).texels;

            if (!rc_box2i_is_equal(a, b) && rc_box2i_intersects(grown, b)) {
                return false;
            }
        }
    }

    return true;
}


// True if codepoint is in ranges.
static bool holds(rc_view_codepoint_range ranges, uint32_t codepoint)
{
    for (uint32_t i = 0; i < ranges.num; i++) {
        rc_codepoint_range range = rc_view_codepoint_range_get(ranges, i);

        if (codepoint >= range.first && codepoint <= range.last) {
            return true;
        }
    }

    return false;
}


// How many codepoints ranges hold, counting any overlap twice.
static uint32_t codepoints_in(rc_view_codepoint_range ranges)
{
    uint32_t count = 0;

    for (uint32_t i = 0; i < ranges.num; i++) {
        rc_codepoint_range range = rc_view_codepoint_range_get(ranges, i);

        count += range.last - range.first + 1;
    }

    return count;
}


// True if end, the end of a table, is no further on in memory than the start of atlas.
static bool ends_before(const void *end, rc_image atlas)
{
    return (uintptr_t)end <= (uintptr_t)atlas.pixels.data;
}


// bytes newly allocated in arena and filled with junk.
static const uint8_t *junk_in(rc_arena *arena, uint32_t bytes)
{
    uint8_t *junk = rc_arena_alloc(arena, bytes);

    rc_memset(junk, 0xff, bytes);
    return junk;
}


// Restore arena to mark, then fill bytes from there with junk, returning where they start.
static const uint8_t *refill_from(rc_arena *arena, rc_arena_mark mark, uint32_t bytes)
{
    rc_arena_restore(arena, mark);
    return junk_in(arena, bytes);
}


// The automatic atlas size before size.
static rc_vec2i previous_atlas_size(rc_vec2i size)
{
    return size.x == size.y ? rc_vec2i_make(size.x, size.y / 2) : rc_vec2i_make(size.x / 2, size.y);
}


// True if arena's allocation position is mark.
static bool is_at(const rc_arena *arena, rc_arena_mark mark)
{
    rc_arena_mark now = rc_arena_save(arena);

    return now.chunk == mark.chunk && now.top == mark.top;
}


// ---- finding glyphs ----

// A desc of zeros builds ASCII at 16 pixels per em, each character with a glyph of its own.
RC_TEST_STEP(font, the_defaults_are_ascii_at_16, fix)
{
    rc_font font = build(load_roboto(&fix->data), (rc_font_desc) {0}, &fix->arena, fix->scratch).font;

    RC_CHECK(font.size, ==, 16.0f);
    RC_CHECK(font.spread, ==, 2.0f);
    RC_CHECK(font.glyphs.num, ==, 97u);
    RC_CHECK(rc_font_find(&font, ' '), ==, 1u);
    RC_CHECK(rc_font_find(&font, '~'), ==, 95u);
    RC_CHECK(rc_font_quads(&font, 95).num, ==, 1u);
    RC_CHECK(rc_view_font_glyph_get(font.glyphs, 96).first_quad, ==, font.quads.num);
    RC_CHECK(rc_font_find(&font, 0x1f), ==, 0u);
    RC_CHECK(rc_font_find(&font, 0x7f), ==, 0u);
    RC_CHECK(rc_font_find(&font, CODEPOINT_E_ACUTE), ==, 0u);
    RC_CHECK(are_apart(&font, RC_FONT_DEFAULT_GAP), ==, true);
}


// Ranges in any order, overlapping, inside one another or repeated, build the same font as the
// same codepoints sorted.
RC_TEST_STEP(font, ranges_go_in_any_order, fix)
{
    static const rc_codepoint_range jumbled[] = {{'x', 'x'}, {'c', 'e'}, {'a', 'b'}, {'d', 'd'}, {'b', 'd'}, {'x', 'x'}};
    static const rc_codepoint_range sorted[] = {{'a', 'e'}, {'x', 'x'}};
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_font_result a = build(bytes, desc_of((rc_view_codepoint_range) RC_VIEW(jumbled), 20.0f), &fix->arena, fix->scratch);
    rc_font_result b = build(bytes, desc_of((rc_view_codepoint_range) RC_VIEW(sorted), 20.0f), &fix->arena, fix->scratch);

    RC_CHECK(a.font.runs.num, ==, 3u);
    RC_CHECK(rc_font_find(&a.font, 'a'), ==, 1u);
    RC_CHECK(rc_font_find(&a.font, 'e'), ==, 5u);
    RC_CHECK(rc_font_find(&a.font, 'x'), ==, 6u);
    RC_CHECK(rc_font_find(&a.font, 'f'), ==, 0u);
    RC_CHECK(rc_font_find(&a.font, 'w'), ==, 0u);
    RC_CHECK(rc_font_find(&a.font, 'y'), ==, 0u);
    RC_CHECK(hash_tables(a.font), ==, hash_tables(b.font));
    RC_CHECK(hash_image(a.atlas), ==, hash_image(b.atlas));
}


// Ranges that touch make one run.
RC_TEST_STEP(font, touching_ranges_make_one_run, fix)
{
    static const rc_codepoint_range touching[] = {{'d', 'f'}, {'a', 'c'}};
    rc_font font = build(load_roboto(&fix->data), desc_of((rc_view_codepoint_range) RC_VIEW(touching), 16.0f), &fix->arena,
                         fix->scratch).font;

    RC_CHECK(font.runs.num, ==, 2u);
    RC_CHECK(rc_font_find(&font, 'f'), ==, 6u);
}


// A range across codepoints the font lacks makes a run either side of them.
RC_TEST_STEP(font, runs_break_where_the_font_has_no_glyph, fix)
{
    static const rc_codepoint_range across[] = {{0x7e, 0xa1}};
    rc_font font = build(load_roboto(&fix->data), desc_of((rc_view_codepoint_range) RC_VIEW(across), 16.0f), &fix->arena,
                         fix->scratch).font;

    RC_CHECK(font.runs.num, ==, 3u);
    RC_CHECK(rc_view_font_run_get(font.runs, 0).first_codepoint, ==, 0x7eu);
    RC_CHECK(rc_view_font_run_get(font.runs, 1).first_codepoint, ==, 0xa0u);
    RC_CHECK(rc_view_font_run_get(font.runs, 2).first_codepoint, ==, (uint32_t)RC_FONT_END_CODEPOINT);
    RC_CHECK(rc_view_font_run_get(font.runs, 2).first_glyph, ==, 4u);
    RC_CHECK(rc_font_find(&font, 0x7e), ==, 1u);
    RC_CHECK(rc_font_find(&font, 0x7f), ==, 0u);
    RC_CHECK(rc_font_find(&font, 0x9f), ==, 0u);
    RC_CHECK(rc_font_find(&font, 0xa0), ==, 2u);
    RC_CHECK(rc_font_find(&font, 0xa1), ==, 3u);
    RC_CHECK(rc_font_find(&font, 0xa2), ==, 0u);
}


// Codepoints before the first run, after the last, and past Unicode's end find nothing.
RC_TEST_STEP(font, finding_past_the_ends_gives_notdef, fix)
{
    static const rc_codepoint_range last[] = {{'A', 'A'}, {0x10fffd, 0x10ffff}};
    rc_font font = build(load_roboto(&fix->data), desc_of((rc_view_codepoint_range) RC_VIEW(last), 16.0f), &fix->arena, fix->scratch).font;

    RC_CHECK(rc_font_find(&font, 0), ==, 0u);
    RC_CHECK(rc_font_find(&font, 'A' - 1), ==, 0u);
    RC_CHECK(rc_font_find(&font, 'A'), ==, 1u);
    RC_CHECK(rc_font_find(&font, 'A' + 1), ==, 0u);
    RC_CHECK(rc_font_find(&font, 0x10ffff), ==, 0u);
    RC_CHECK(rc_font_find(&font, RC_FONT_END_CODEPOINT), ==, 0u);
    RC_CHECK(rc_font_find(&font, UINT32_MAX), ==, 0u);
}


// Two codepoints the font draws with one glyph each get a glyph of their own, with the same quads.
RC_TEST_STEP(font, codepoints_sharing_a_glyph_share_texels, fix)
{
    static const rc_codepoint_range omegas[] = {{CODEPOINT_OMEGA, CODEPOINT_OMEGA}, {CODEPOINT_OHM, CODEPOINT_OHM}};
    rc_font font = build(load_roboto(&fix->data), desc_of((rc_view_codepoint_range) RC_VIEW(omegas), 16.0f), &fix->arena,
                         fix->scratch).font;
    rc_font_quad omega = only_quad(&font, rc_font_find(&font, CODEPOINT_OMEGA));
    rc_font_quad ohm = only_quad(&font, rc_font_find(&font, CODEPOINT_OHM));

    RC_CHECK(rc_font_find(&font, CODEPOINT_OMEGA), ==, 1u);
    RC_CHECK(rc_font_find(&font, CODEPOINT_OHM), ==, 2u);
    RC_CHECK(rc_box2f_is_equal(omega.box, ohm.box), ==, true);
    RC_CHECK(rc_box2i_is_equal(omega.texels, ohm.texels), ==, true);
}


// A font of zeros finds nothing, and its .notdef draws nothing.
RC_TEST_STEP(font, a_font_of_zeros_is_empty, fix)
{
    rc_font font = {0};

    (void)fix;
    RC_CHECK(rc_font_find(&font, 'A'), ==, 0u);
    RC_CHECK(rc_font_quads(&font, 0).num, ==, 0u);
}


// Each named set has the characters of its encoding, and Latin-9 swaps eight of Latin-1's.
RC_TEST_STEP(font, the_named_sets_hold_their_encodings, fix)
{
    static const rc_codepoint_range ascii[] = {RC_CODEPOINTS_ASCII};
    static const rc_codepoint_range latin_1[] = {RC_CODEPOINTS_LATIN_1};
    static const rc_codepoint_range latin_9[] = {RC_CODEPOINTS_LATIN_9};
    static const rc_codepoint_range windows_1252[] = {RC_CODEPOINTS_WINDOWS_1252};
    static const uint32_t latin_9_drops[] = {0xa4, 0xa6, 0xa8, 0xb4, 0xb8, 0xbc, 0xbd, 0xbe};
    static const uint32_t latin_9_adds[] = {0x20ac, 0x160, 0x161, 0x17d, 0x17e, 0x152, 0x153, 0x178};

    (void)fix;
    RC_CHECK(codepoints_in((rc_view_codepoint_range) RC_VIEW(ascii)), ==, 95u);
    RC_CHECK(codepoints_in((rc_view_codepoint_range) RC_VIEW(latin_1)), ==, 191u);
    RC_CHECK(codepoints_in((rc_view_codepoint_range) RC_VIEW(latin_9)), ==, 191u);
    RC_CHECK(codepoints_in((rc_view_codepoint_range) RC_VIEW(windows_1252)), ==, 218u);
    RC_CHECK(holds((rc_view_codepoint_range) RC_VIEW(windows_1252), 0x2122), ==, true);
    RC_CHECK(holds((rc_view_codepoint_range) RC_VIEW(windows_1252), 0x81), ==, false);

    for (uint32_t i = 0; i < RC_COUNT(latin_9_drops); i++) {
        RC_CHECK(holds((rc_view_codepoint_range) RC_VIEW(latin_1), latin_9_drops[i]), ==, true);
        RC_CHECK(holds((rc_view_codepoint_range) RC_VIEW(latin_9), latin_9_drops[i]), ==, false);
        RC_CHECK(holds((rc_view_codepoint_range) RC_VIEW(latin_9), latin_9_adds[i]), ==, true);
    }
}


// ---- glyphs and metrics ----

// Advances and line metrics are the font's, scaled to texels, with descent a distance down.
RC_TEST_STEP(font, metrics_are_the_fonts_in_texels, fix)
{
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_ttf ttf = roboto(bytes);
    rc_font font = build(bytes, desc_of((rc_view_codepoint_range) {0}, 24.0f), &fix->arena, fix->scratch).font;
    float scale = 24.0f / (float)ttf.units_per_em;

    RC_CHECK(font.ascent, ==, (float)ttf.ascent * scale);
    RC_CHECK(font.descent, ==, -(float)ttf.descent * scale);
    RC_CHECK(font.line_gap, ==, (float)ttf.line_gap * scale);
    RC_CHECK(font.descent > 0.0f, ==, true);
    RC_CHECK(rc_view_font_glyph_get(font.glyphs, 0).advance, ==, (float)rc_ttf_advance(&ttf, 0) * scale);

    for (uint32_t codepoint = ' '; codepoint <= '~'; codepoint++) {
        float advance = rc_view_font_glyph_get(font.glyphs, rc_font_find(&font, codepoint)).advance;

        RC_CHECK(advance, ==, (float)rc_ttf_advance(&ttf, rc_ttf_glyph(&ttf, codepoint)) * scale);
    }
}


// The spread is an eighth of the size, rounded up to whole texels, and never under 2.
RC_TEST_STEP(font, the_spread_is_an_eighth_of_the_size, fix)
{
    static const float sizes[] = {8.0f, 16.0f, 16.5f, 17.0f, 40.0f};
    static const float spreads[] = {2.0f, 2.0f, 3.0f, 3.0f, 5.0f};
    rc_view_bytes bytes = load_roboto(&fix->data);

    for (uint32_t i = 0; i < RC_COUNT(sizes); i++) {
        rc_font font = build(bytes, desc_of((rc_view_codepoint_range) {0}, sizes[i]), &fix->arena, fix->scratch).font;

        RC_CHECK(font.spread, ==, spreads[i]);
    }
}


// A space moves the pen on but draws nothing; .notdef draws its box.
RC_TEST_STEP(font, a_space_has_no_quads, fix)
{
    rc_font font = build(load_roboto(&fix->data), (rc_font_desc) {0}, &fix->arena, fix->scratch).font;
    uint32_t space = rc_font_find(&font, ' ');

    RC_CHECK(rc_font_quads(&font, space).num, ==, 0u);
    RC_CHECK(rc_view_font_glyph_get(font.glyphs, space).advance > 0.0f, ==, true);
    RC_CHECK(rc_font_quads(&font, 0).num, ==, 1u);
}


// Each simple glyph's rectangle of the atlas is its field rasterised alone, and its box is where
// that field sits from the pen, moved as the font places the glyph: Roboto moves 8 and & left by
// a font unit, their left side bearing less their least x.
RC_TEST_STEP(font, rectangles_hold_their_glyphs_fields, fix)
{
    static const uint32_t codepoints[] = {'a', 'g', 'R', 'S', '8', '&', '@', '%', 0x20ac};
    static const rc_codepoint_range latin[] = {RC_CODEPOINTS_WINDOWS_1252};
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_ttf ttf = roboto(bytes);
    rc_font_result built = build(bytes, desc_of((rc_view_codepoint_range) RC_VIEW(latin), 32.0f), &fix->arena, fix->scratch);
    rc_mat22f flip = flip_at(&ttf, 32.0f);

    for (uint32_t i = 0; i < RC_COUNT(codepoints); i++) {
        uint32_t glyph = rc_ttf_glyph(&ttf, codepoints[i]);
        rc_font_quad quad = only_quad(&built.font, rc_font_find(&built.font, codepoints[i]));
        expected want = expected_of(&ttf, glyph, rc_mat23f_from_mat22f(flip), 4, &fix->arena, fix->scratch);
        rc_vec2f placement = placement_of(&ttf, glyph, flip, &fix->arena, fix->scratch);

        RC_CHECK(is_same(texels_of(built.atlas, quad), want.field), ==, true);
        RC_CHECK(rc_box2f_is_equal(quad.box, rc_box2f_translate(want.box, placement)), ==, true);
    }
}


// Every rectangle is inside the atlas and at least the gap from the others, and every texel
// outside them is fully outside.
RC_TEST_STEP(font, rectangles_keep_their_distance, fix)
{
    static const rc_codepoint_range latin[] = {RC_CODEPOINTS_LATIN_1};
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_font_desc desc = {.size = 20.0f, .codepoints = RC_VIEW(latin), .gap = 5};
    rc_font_result built = build(bytes, desc, &fix->arena, fix->scratch);

    RC_CHECK(are_apart(&built.font, 5), ==, true);
    RC_CHECK(is_clear_between(&built.font, built.atlas), ==, true);
}


// ---- composites ----

// e with an acute accent is a quad for each of its parts, drawn from their own glyphs' rectangles
// and moved to where the composite places them.
RC_TEST_STEP(font, composites_share_their_parts_rectangles, fix)
{
    static const rc_codepoint_range latin[] = {RC_CODEPOINTS_LATIN_1};
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_ttf ttf = roboto(bytes);
    rc_font font = build(bytes, desc_of((rc_view_codepoint_range) RC_VIEW(latin), 16.0f), &fix->arena, fix->scratch).font;
    rc_view_font_quad quads = rc_font_quads(&font, rc_font_find(&font, CODEPOINT_E_ACUTE));
    rc_font_quad e = only_quad(&font, rc_font_find(&font, 'e'));
    rc_font_quad acute = only_quad(&font, rc_font_find(&font, CODEPOINT_ACUTE));
    rc_vec2f moved = rc_mat22f_vec2f_mul(flip_at(&ttf, 16.0f), rc_vec2f_make(340.0f, 0.0f));

    RC_CHECK(rc_ttf_glyph(&ttf, 'e'), ==, (uint32_t)GLYPH_E);
    RC_CHECK(rc_ttf_glyph(&ttf, CODEPOINT_ACUTE), ==, (uint32_t)GLYPH_ACUTE);
    RC_CHECK(quads.num, ==, 2u);
    RC_CHECK(rc_box2i_is_equal(rc_view_font_quad_get(quads, 0).texels, e.texels), ==, true);
    RC_CHECK(rc_box2f_is_equal(rc_view_font_quad_get(quads, 0).box, e.box), ==, true);
    RC_CHECK(rc_box2i_is_equal(rc_view_font_quad_get(quads, 1).texels, acute.texels), ==, true);
    RC_CHECK(rc_box2f_is_equal(rc_view_font_quad_get(quads, 1).box, rc_box2f_translate(acute.box, moved)), ==, true);
}


// True if rot leaves a part as it is, so the part is only moved.
static bool is_identity(rc_mat22f rot)
{
    rc_mat22f identity = rc_mat22f_make_identity();

    return rc_vec2f_is_equal(rot.cx, identity.cx) && rc_vec2f_is_equal(rot.cy, identity.cy);
}


// True if quad draws part of a glyph: from a rectangle of the part's simple glyph rasterised alone
// and moved, if the part is only moved, or else from one rasterised under the part's transform.
static bool draws_part(rc_image atlas, rc_font_quad quad, const rc_ttf *ttf, rc_ttf_part part, float size, int32_t spread, rc_arena *arena,
                       rc_arena scratch)
{
    rc_mat22f flip = flip_at(ttf, size);
    bool moved = is_identity(part.transform.rot);
    rc_mat23f transform = moved ? rc_mat23f_from_mat22f(flip) : rc_mat22f_mat23f_mul(flip, part.transform);
    rc_vec2f offset = moved ? rc_mat22f_vec2f_mul(flip, part.transform.trans) : rc_vec2f_make_zero();
    expected want = expected_of(ttf, part.glyph, transform, spread, arena, scratch);

    if (!is_same(texels_of(atlas, quad), want.field)) {
        return false;
    }

    return rc_box2f_is_equal(quad.box, rc_box2f_translate(want.box, offset));
}


// True if codepoint, built alone, is drawn by a quad for each of its parts, in order.
static bool draws_parts(rc_view_bytes bytes, uint32_t codepoint, float size, rc_arena *arena, rc_arena scratch)
{
    rc_codepoint_range only[] = {{codepoint, codepoint}};
    rc_ttf ttf = roboto(bytes);
    rc_font_result built = build(bytes, desc_of((rc_view_codepoint_range) RC_VIEW(only), size), arena, scratch);
    rc_ttf_parts_result parts = rc_ttf_parts(&ttf, rc_ttf_glyph(&ttf, codepoint), arena, scratch);
    rc_view_font_quad quads = rc_font_quads(&built.font, 1);
    int32_t spread = (int32_t)built.font.spread;

    if (quads.num != parts.parts.num) {
        return false;
    }

    for (uint32_t i = 0; i < parts.parts.num; i++) {
        rc_ttf_part part = rc_view_ttf_part_get(parts.parts, i);

        if (!draws_part(built.atlas, rc_view_font_quad_get(quads, i), &ttf, part, size, spread, arena, scratch)) {
            return false;
        }
    }

    return true;
}


// The en dash is Roboto's bar stretched 1.2 times as wide, so it gets a rectangle of its own,
// rasterised stretched, not the bar's.
RC_TEST_STEP(font, a_stretched_part_gets_its_own_rectangle, fix)
{
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_ttf ttf = roboto(bytes);
    rc_ttf_parts_result parts = rc_ttf_parts(&ttf, rc_ttf_glyph(&ttf, CODEPOINT_EN_DASH), &fix->arena, fix->scratch);
    rc_ttf_part bar = rc_view_ttf_part_get(parts.parts, 0);

    RC_CHECK(parts.parts.num, ==, 1u);
    RC_CHECK(bar.glyph, ==, (uint32_t)GLYPH_BAR);
    RC_CHECK(bar.transform.rot.cx.x > 1.1f, ==, true);
    RC_CHECK(draws_parts(bytes, CODEPOINT_EN_DASH, 40.0f, &fix->arena, fix->scratch), ==, true);
}


// Three stretched bars in one glyph get a rectangle each, in order.
RC_TEST_STEP(font, stretched_parts_keep_their_order, fix)
{
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_ttf ttf = roboto(bytes);
    rc_ttf_parts_result parts = rc_ttf_parts(&ttf, rc_ttf_glyph(&ttf, CODEPOINT_THREE_DASHES), &fix->arena, fix->scratch);

    RC_CHECK(parts.parts.num, ==, 3u);
    RC_CHECK(draws_parts(bytes, CODEPOINT_THREE_DASHES, 24.0f, &fix->arena, fix->scratch), ==, true);
}


// Parts turned half way round, flipped, or squashed beside one only moved, get rectangles drawn
// that way, and the moved one shares its glyph's own.
RC_TEST_STEP(font, turned_and_flipped_parts_get_their_own_rectangles, fix)
{
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_ttf ttf = roboto(bytes);
    rc_ttf_parts_result turned = rc_ttf_parts(&ttf, rc_ttf_glyph(&ttf, CODEPOINT_TURNED_COMMA), &fix->arena, fix->scratch);
    rc_ttf_parts_result flipped = rc_ttf_parts(&ttf, rc_ttf_glyph(&ttf, CODEPOINT_MIRRORED), &fix->arena, fix->scratch);
    rc_ttf_parts_result mixed = rc_ttf_parts(&ttf, rc_ttf_glyph(&ttf, CODEPOINT_AT_MOST), &fix->arena, fix->scratch);
    rc_mat22f half_turn = rc_view_ttf_part_get(turned.parts, 0).transform.rot;

    RC_CHECK(half_turn.cx.x, ==, -1.0f);
    RC_CHECK(half_turn.cy.y, ==, -1.0f);
    RC_CHECK(rc_mat22f_determinant(rc_view_ttf_part_get(flipped.parts, 0).transform.rot) < 0.0f, ==, true);
    RC_CHECK(is_identity(rc_view_ttf_part_get(mixed.parts, 0).transform.rot), ==, false);
    RC_CHECK(is_identity(rc_view_ttf_part_get(mixed.parts, 1).transform.rot), ==, true);
    RC_CHECK(draws_parts(bytes, CODEPOINT_TURNED_COMMA, 32.0f, &fix->arena, fix->scratch), ==, true);
    RC_CHECK(draws_parts(bytes, CODEPOINT_MIRRORED, 32.0f, &fix->arena, fix->scratch), ==, true);
    RC_CHECK(draws_parts(bytes, CODEPOINT_AT_MOST, 32.0f, &fix->arena, fix->scratch), ==, true);
}


// ---- malformed glyphs ----

// The big-endian number of count bytes at in bytes.
static uint32_t read_be(rc_view_bytes bytes, uint32_t at, uint32_t count)
{
    uint32_t value = 0;

    for (uint32_t i = 0; i < count; i++) {
        value = value << 8 | rc_view_bytes_get(bytes, at + i);
    }

    return value;
}


// Where glyph's data starts in glyf, from loca.
static uint32_t glyph_offset(const rc_ttf *ttf, uint32_t glyph)
{
    if (ttf->long_offsets) {
        return read_be(ttf->loca, glyph * 4, 4);
    }

    return read_be(ttf->loca, glyph * 2, 2) * 2;
}


// Roboto with glyph made malformed, claiming more contours than its data holds.
static rc_view_bytes with_broken(rc_view_bytes bytes, uint32_t glyph, rc_arena *arena)
{
    rc_ttf ttf = roboto(bytes);
    rc_span_bytes copy = rc_array_bytes_from_view(bytes, 0, arena).span;
    uint32_t at = (uint32_t)(ttf.glyf.data - bytes.data) + glyph_offset(&ttf, glyph);

    rc_span_bytes_set(copy, at, 0x7f);
    rc_span_bytes_set(copy, at + 1, 0xff);
    return copy.view;
}


// Where the table tagged tag starts in font, from its directory.
static uint32_t table_offset(rc_view_bytes font, uint32_t tag)
{
    uint32_t count = read_be(font, 4, 2);

    for (uint32_t i = 0; i < count; i++) {
        uint32_t record = 12 + i * 16;

        if (read_be(font, record, 4) == tag) {
            return read_be(font, record + 8, 4);
        }
    }

    return 0;
}


// A copy of font with the big-endian 16-bit value at in it set to value.
static rc_view_bytes with_u16(rc_view_bytes font, uint32_t at, uint32_t value, rc_arena *arena)
{
    rc_span_bytes copy = rc_array_bytes_from_view(font, 0, arena).span;

    rc_span_bytes_set(copy, at, (uint8_t)(value >> 8));
    rc_span_bytes_set(copy, at + 1, (uint8_t)value);
    return copy.view;
}


// A copy of font whose cmap subtables all claim to be for the Mac's own encodings, not Unicode.
static rc_view_bytes without_unicode(rc_view_bytes font, rc_arena *arena)
{
    uint32_t cmap = table_offset(font, TAG_CMAP);
    uint32_t count = read_be(font, cmap + 2, 2);
    rc_span_bytes copy = rc_array_bytes_from_view(font, 0, arena).span;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t record = cmap + 4 + i * 8;

        rc_span_bytes_set(copy, record, 0);
        rc_span_bytes_set(copy, record + 1, 1);
        rc_span_bytes_set(copy, record + 2, 0);
        rc_span_bytes_set(copy, record + 3, 0);
    }

    return copy.view;
}


// A font whose tables are malformed, or which maps no Unicode codepoints, is an error that leaves
// the arena as it was.
RC_TEST_STEP(font, broken_tables_are_errors, fix)
{
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_view_bytes no_em = with_u16(bytes, table_offset(bytes, TAG_HEAD) + 18, 0, &fix->data);
    rc_view_bytes no_unicode = without_unicode(bytes, &fix->data);
    rc_arena_mark arena = rc_arena_save(&fix->arena);
    rc_font_desc desc = {0};

    RC_CHECK(rc_font_make(no_em, &desc, &fix->arena, fix->scratch).error, ==, (uint8_t)RC_FONT_ERROR_BAD_TABLE);
    RC_CHECK(rc_font_make(no_unicode, &desc, &fix->arena, fix->scratch).error, ==, (uint8_t)RC_FONT_ERROR_NO_UNICODE);
    RC_CHECK(is_at(&fix->arena, arena), ==, true);
}


// A codepoint whose glyph is malformed draws as .notdef, and so does one whose composite uses it,
// while the rest of the font is built as usual.
RC_TEST_STEP(font, a_malformed_glyph_is_left_out, fix)
{
    static const rc_codepoint_range latin[] = {RC_CODEPOINTS_LATIN_1};
    rc_view_bytes broken = with_broken(load_roboto(&fix->data), GLYPH_E, &fix->data);
    rc_ttf ttf = roboto(broken);
    rc_ttf_outline_result outline = rc_ttf_outline(&ttf, GLYPH_E, rc_mat23f_make_identity(), &fix->arena, fix->scratch);
    rc_font font = build(broken, desc_of((rc_view_codepoint_range) RC_VIEW(latin), 16.0f), &fix->arena, fix->scratch).font;

    RC_CHECK(outline.error, ==, (uint8_t)RC_TTF_ERROR_BAD_GLYPH);
    RC_CHECK(rc_font_find(&font, 'e'), ==, 0u);
    RC_CHECK(rc_font_find(&font, CODEPOINT_E_ACUTE), ==, 0u);
    RC_CHECK(rc_font_find(&font, 'd') + 1, ==, rc_font_find(&font, 'f'));
    RC_CHECK(rc_font_quads(&font, rc_font_find(&font, CODEPOINT_ACUTE)).num, ==, 1u);
}


// A malformed .notdef still moves the pen on, but draws nothing.
RC_TEST_STEP(font, a_malformed_notdef_draws_nothing, fix)
{
    rc_view_bytes broken = with_broken(load_roboto(&fix->data), 0, &fix->data);
    rc_ttf ttf = roboto(broken);
    rc_font font = build(broken, (rc_font_desc) {0}, &fix->arena, fix->scratch).font;

    RC_CHECK(rc_font_quads(&font, 0).num, ==, 0u);
    RC_CHECK(rc_view_font_glyph_get(font.glyphs, 0).advance, ==, (float)rc_ttf_advance(&ttf, 0) * 16.0f / (float)ttf.units_per_em);
    RC_CHECK(rc_font_quads(&font, rc_font_find(&font, 'A')).num, ==, 1u);
}


// ---- the atlas ----

// The atlas is the first automatic size the glyphs fit: they don't fit the one before it.
RC_TEST_STEP(font, the_atlas_is_the_smallest_that_fits, fix)
{
    static const rc_codepoint_range latin[] = {RC_CODEPOINTS_LATIN_1};
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_font_desc desc = desc_of((rc_view_codepoint_range) RC_VIEW(latin), 48.0f);
    rc_font font = build(bytes, desc, &fix->arena, fix->scratch).font;
    rc_vec2i size = font.atlas_size;
    rc_font_desc smaller = {.size = 48.0f, .codepoints = RC_VIEW(latin), .atlas_size = previous_atlas_size(size)};

    RC_CHECK(size.x, ==, 512);
    RC_CHECK(size.y, ==, 512);
    RC_CHECK(rc_font_make(bytes, &smaller, &fix->arena, fix->scratch).error, ==, (uint8_t)RC_FONT_ERROR_TOO_BIG);
}


// An atlas size asked for is the size used.
RC_TEST_STEP(font, an_atlas_size_given_is_kept, fix)
{
    rc_font_desc desc = {.atlas_size = rc_vec2i_make(300, 200)};
    rc_font_result built = build(load_roboto(&fix->data), desc, &fix->arena, fix->scratch);

    RC_CHECK(built.font.atlas_size.x, ==, 300);
    RC_CHECK(built.font.atlas_size.y, ==, 200);
    RC_CHECK(rc_vec2i_is_equal(built.atlas.size, built.font.atlas_size), ==, true);
    RC_CHECK(are_apart(&built.font, RC_FONT_DEFAULT_GAP), ==, true);
}


// The atlas comes last in the arena, after the tables, so restoring the arena to the atlas's mark
// drops it and keeps the font, even once the space it took is used again. The arena's chunk holds
// all of a font this small, so where things are in it can be compared.
RC_TEST_STEP(font, dropping_the_atlas_keeps_the_font, fix)
{
    rc_font_result built = build(load_roboto(&fix->data), (rc_font_desc) {0}, &fix->arena, fix->scratch);
    uint32_t tables_hash = hash_tables(built.font);
    const uint8_t *reused = refill_from(&fix->arena, built.atlas_mark, built.atlas.pixels.num);

    RC_CHECK(ends_before(built.font.runs.data + built.font.runs.num, built.atlas), ==, true);
    RC_CHECK(ends_before(built.font.glyphs.data + built.font.glyphs.num, built.atlas), ==, true);
    RC_CHECK(ends_before(built.font.quads.data + built.font.quads.num, built.atlas), ==, true);
    RC_CHECK(reused == built.atlas.pixels.data, ==, true);
    RC_CHECK(hash_tables(built.font), ==, tables_hash);
    RC_CHECK(rc_font_find(&built.font, 'A'), ==, 34u);
}


// Building two fonts in one arena, one after the other, gives each the same as building it alone.
RC_TEST_STEP(font, fonts_can_share_an_arena, fix)
{
    static const rc_codepoint_range digits[] = {{'0', '9'}};
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_font_desc ascii = {0};
    rc_font_desc numbers = desc_of((rc_view_codepoint_range) RC_VIEW(digits), 24.0f);
    rc_font_result first = build(bytes, ascii, &fix->arena, fix->scratch);
    rc_font_result second = build(bytes, numbers, &fix->arena, fix->scratch);
    uint32_t first_hash = hash_tables(first.font);
    uint32_t first_atlas = hash_image(first.atlas);
    uint32_t second_hash = hash_tables(second.font);
    uint32_t second_atlas = hash_image(second.atlas);

    rc_arena_reset(&fix->arena);
    dirty(&fix->arena);
    RC_CHECK(hash_tables(build(bytes, numbers, &fix->arena, fix->scratch).font), ==, second_hash);
    RC_CHECK(hash_image(build(bytes, numbers, &fix->arena, fix->scratch).atlas), ==, second_atlas);
    RC_CHECK(first_hash != second_hash, ==, true);
    RC_CHECK(first_atlas != second_atlas, ==, true);
}


// ---- errors ----

// Glyphs too big for the atlas asked for, or any atlas, are an error that leaves the arena as it
// was.
RC_TEST_STEP(font, glyphs_too_big_are_an_error, fix)
{
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_font_desc cramped = {.atlas_size = rc_vec2i_make(16, 16)};
    rc_font_desc huge = {.size = (float)RC_FONT_MAX_SIZE};
    rc_arena_mark arena = rc_arena_save(&fix->arena);
    rc_font_result too_small = rc_font_make(bytes, &cramped, &fix->arena, fix->scratch);
    rc_font_result too_big = rc_font_make(bytes, &huge, &fix->arena, fix->scratch);

    RC_CHECK(too_small.error, ==, (uint8_t)RC_FONT_ERROR_TOO_BIG);
    RC_CHECK(too_big.error, ==, (uint8_t)RC_FONT_ERROR_TOO_BIG);
    RC_CHECK(too_small.font.glyphs.num, ==, 0u);
    RC_CHECK(too_small.atlas.size.x, ==, 0);
    RC_CHECK(too_small.atlas_mark.chunk, ==, 0u);
    RC_CHECK(is_at(&fix->arena, arena), ==, true);
}


// Glyphs that each fit an atlas but together need more than the largest are an error, which
// leaves the arena as it was.
RC_TEST_STEP(font, the_automatic_atlas_stops_at_its_largest, fix)
{
    static const rc_codepoint_range three[] = {{'I', 'I'}, {'l', 'l'}, {'1', '1'}};
    rc_view_bytes bytes = load_roboto(&fix->data);
    rc_font_desc desc = desc_of((rc_view_codepoint_range) RC_VIEW(three), 7000.0f);
    rc_arena_mark arena = rc_arena_save(&fix->arena);
    rc_font_result built = rc_font_make(bytes, &desc, &fix->arena, fix->scratch);

    RC_CHECK(built.error, ==, (uint8_t)RC_FONT_ERROR_TOO_BIG);
    RC_CHECK(is_at(&fix->arena, arena), ==, true);
}


// Data that isn't a TrueType font is an error that leaves the arena as it was.
RC_TEST_STEP(font, what_is_not_a_font_is_an_error, fix)
{
    static const uint8_t junk[] = {0x00, 0x01, 0x00, 0x00, 0x00, 0x09};
    rc_arena_mark arena = rc_arena_save(&fix->arena);
    rc_font_desc desc = {0};
    rc_font_result empty = rc_font_make((rc_view_bytes) {0}, &desc, &fix->arena, fix->scratch);
    rc_font_result cut_short = rc_font_make((rc_view_bytes) RC_VIEW(junk), &desc, &fix->arena, fix->scratch);

    RC_CHECK(empty.error, ==, (uint8_t)RC_FONT_ERROR_NOT_TRUETYPE);
    RC_CHECK(cut_short.error, ==, (uint8_t)RC_FONT_ERROR_TRUNCATED);
    RC_CHECK(is_at(&fix->arena, arena), ==, true);
}


// ---- every target alike ----

// Windows-1252 at 32 pixels per em, tables and atlas, the same bits on every target.
RC_TEST_STEP(font, roboto_is_the_same_everywhere, fix)
{
    static const rc_codepoint_range latin[] = {RC_CODEPOINTS_WINDOWS_1252};
    rc_font_result built =
        build(load_roboto(&fix->data), desc_of((rc_view_codepoint_range) RC_VIEW(latin), 32.0f), &fix->arena, fix->scratch);

    RC_CHECK(built.font.atlas_size.x, ==, 512);
    RC_CHECK(built.font.atlas_size.y, ==, 256);
    RC_CHECK(hash_tables(built.font), ==, 1867108452u);
    RC_CHECK(hash_image(built.atlas), ==, 2384634757u);
}
