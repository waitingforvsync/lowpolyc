// test_text.c
//
// Tests for laying out text (richc/gfx/text.h) in Roboto: each glyph's quads where the font puts
// them, the pen moved on by advances and down by newlines, strings carried on from one to the next,
// sizes, characters the font lacks, and bounds.

#include "richc/gfx/text.h"

#include "richc/font/roboto.h"
#include "richc/test.h"

enum {
    CODEPOINT_TAB = '\t',
    CODEPOINT_ACUTE_E = 0xe9
};

static const rc_gfx_color red = {1.0f, 0.0f, 0.0f, 1.0f};
static const rc_gfx_color blue = {0.0f, 0.0f, 1.0f, 0.5f};

// Each test lays out its text in one arena, with another for scratch, in a font 32 pixels per em
// of ASCII, e with an acute accent and the replacement character.
RC_TEST_GROUP_DATA(text) {
    rc_arena arena;
    rc_arena scratch;
    rc_font font;
};


// Roboto at size pixels per em, with the characters in ranges.
static rc_font make_font(float size, rc_view_codepoint_range ranges, rc_arena *arena, rc_arena scratch)
{
    rc_font_desc desc = {.size = size, .codepoints = ranges};
    rc_font_result built = rc_font_make(rc_font_roboto(), &desc, arena, scratch);

    RC_CHECK(built.error, ==, (uint8_t)RC_FONT_ERROR_NONE);
    return built.font;
}


RC_TEST_GROUP_INIT(text, fix)
{
    static const rc_codepoint_range ranges[] = {
        RC_CODEPOINTS_ASCII,
        {CODEPOINT_ACUTE_E, CODEPOINT_ACUTE_E},
        {RC_CODEPOINT_REPLACEMENT, RC_CODEPOINT_REPLACEMENT}
    };

    fix->arena = rc_arena_make_default();
    fix->scratch = rc_arena_make_default();
    fix->font = make_font(32.0f, (rc_view_codepoint_range) RC_VIEW(ranges), &fix->arena, fix->scratch);
}


RC_TEST_GROUP_DEINIT(text, fix)
{
    rc_arena_release(&fix->scratch);
    rc_arena_release(&fix->arena);
}


// ---- helpers ----

// A pen at a position with a fraction, size pixels per em.
static rc_text_pen pen_of(float size)
{
    return (rc_text_pen) {.origin = {100.25f, 50.5f}, .size = size, .color = red};
}


// The quads pen appends for text, from none.
static rc_view_text_quad lay_out(const rc_font *font, rc_text_pen *pen, rc_str text, rc_arena *arena)
{
    rc_array_text_quad quads = {0};

    rc_text_append(&quads, pen, font, text, arena);
    return quads.view;
}


// How far codepoint moves a pen on, in texels.
static float advance_of(const rc_font *font, uint32_t codepoint)
{
    return rc_view_font_glyph_get(font->glyphs, rc_font_find(font, codepoint)).advance;
}


// How far down a newline goes, in texels.
static float line_height(const rc_font *font)
{
    return font->ascent + font->descent + font->line_gap;
}


// True if a and b are the same but for rounding.
static bool is_near(float a, float b)
{
    return rc_abs_f32(a - b) < 1e-3f;
}


// True if a and b draw the same thing in the same place.
static bool is_same_quad(rc_text_quad a, rc_text_quad b)
{
    if (!rc_box2f_is_equal(a.box, b.box) || !rc_box2f_is_equal(a.texels, b.texels)) {
        return false;
    }

    if (a.color.r != b.color.r || a.color.g != b.color.g || a.color.b != b.color.b || a.color.a != b.color.a) {
        return false;
    }

    return a.thickening == b.thickening;
}


// True if a and b are the same quads, in the same order.
static bool are_same_quads(rc_view_text_quad a, rc_view_text_quad b)
{
    if (a.num != b.num) {
        return false;
    }

    for (uint32_t i = 0; i < a.num; i++) {
        if (!is_same_quad(rc_view_text_quad_get(a, i), rc_view_text_quad_get(b, i))) {
            return false;
        }
    }

    return true;
}


// True if a and b draw the same rectangles of the atlas, wherever they draw them.
static bool are_same_texels(rc_view_text_quad a, rc_view_text_quad b)
{
    if (a.num != b.num) {
        return false;
    }

    for (uint32_t i = 0; i < a.num; i++) {
        if (!rc_box2f_is_equal(rc_view_text_quad_get(a, i).texels, rc_view_text_quad_get(b, i).texels)) {
            return false;
        }
    }

    return true;
}


// ---- glyphs ----

// Each quad is the font's, scaled by the size drawn over the size built and moved to the pen, which
// a fraction of a pixel stays in, with the atlas's rectangle as it is.
RC_TEST_STEP(text, a_glyph_is_scaled_and_moved_to_the_pen, fix)
{
    rc_text_pen pen = pen_of(48.0f);
    rc_view_text_quad quads = lay_out(&fix->font, &pen, RC_STR("R"), &fix->arena);
    rc_font_quad source = rc_view_font_quad_get(rc_font_quads(&fix->font, rc_font_find(&fix->font, 'R')), 0);
    rc_text_quad quad = rc_view_text_quad_get(quads, 0);

    RC_CHECK(quads.num, ==, 1u);
    RC_CHECK(rc_box2f_min(quad.box).x, ==, 100.25f + rc_box2f_min(source.box).x * 1.5f);
    RC_CHECK(rc_box2f_min(quad.box).y, ==, 50.5f + rc_box2f_min(source.box).y * 1.5f);
    RC_CHECK(rc_box2f_max(quad.box).x, ==, 100.25f + rc_box2f_max(source.box).x * 1.5f);
    RC_CHECK(rc_box2f_max(quad.box).y, ==, 50.5f + rc_box2f_max(source.box).y * 1.5f);
    RC_CHECK(rc_box2f_min(quad.texels).x, ==, (float)rc_box2i_min(source.texels).x);
    RC_CHECK(rc_box2f_min(quad.texels).y, ==, (float)rc_box2i_min(source.texels).y);
    RC_CHECK(rc_box2f_max(quad.texels).x, ==, (float)rc_box2i_max(source.texels).x);
    RC_CHECK(rc_box2f_max(quad.texels).y, ==, (float)rc_box2i_max(source.texels).y);
    RC_CHECK(quad.color.r, ==, 1.0f);
    RC_CHECK(quad.color.b, ==, 0.0f);
}


// A capital stands on the baseline, above the pen and not below it, as y is down.
RC_TEST_STEP(text, letters_stand_on_the_baseline, fix)
{
    rc_text_pen pen = pen_of(32.0f);
    rc_text_quad quad = rc_view_text_quad_get(lay_out(&fix->font, &pen, RC_STR("H"), &fix->arena), 0);

    RC_CHECK(rc_box2f_max(quad.box).y, ==, 50.5f + fix->font.spread);
    RC_CHECK(rc_box2f_min(quad.box).y, <, 50.5f - 20.0f);
}


// A pen goes on by each glyph's advance, a space's included, which draws nothing.
RC_TEST_STEP(text, the_pen_moves_on_by_advances, fix)
{
    rc_text_pen pen = pen_of(32.0f);
    rc_view_text_quad quads = lay_out(&fix->font, &pen, RC_STR("i W"), &fix->arena);
    float before = advance_of(&fix->font, 'i') + advance_of(&fix->font, ' ');
    rc_font_quad source = rc_view_font_quad_get(rc_font_quads(&fix->font, rc_font_find(&fix->font, 'W')), 0);

    RC_CHECK(quads.num, ==, 2u);
    RC_CHECK(rc_box2f_min(rc_view_text_quad_get(quads, 1).box).x, ==, 100.25f + before + rc_box2f_min(source.box).x);
    RC_CHECK(pen.offset.x, ==, before + advance_of(&fix->font, 'W'));
    RC_CHECK(pen.offset.y, ==, 0.0f);
}


// A letter and its accent are two quads from one place, and the pen goes on once.
RC_TEST_STEP(text, an_accented_letter_is_two_quads, fix)
{
    rc_text_pen accented = pen_of(32.0f);
    rc_text_pen plain = pen_of(32.0f);
    rc_view_text_quad both = lay_out(&fix->font, &accented, RC_STR(u8"\u00e9"), &fix->arena);
    rc_view_text_quad letter = lay_out(&fix->font, &plain, RC_STR("e"), &fix->arena);

    RC_CHECK(both.num, ==, 2u);
    RC_CHECK(letter.num, ==, 1u);
    RC_CHECK_TRUE(is_same_quad(rc_view_text_quad_get(both, 0), rc_view_text_quad_get(letter, 0)));
    RC_CHECK(accented.offset.x, ==, advance_of(&fix->font, CODEPOINT_ACUTE_E));
}


// A size of 0 is the size the font was built for.
RC_TEST_STEP(text, no_size_is_the_fonts_own, fix)
{
    rc_text_pen none = pen_of(0.0f);
    rc_text_pen own = pen_of(32.0f);
    rc_str text = RC_STR("Same\nsize");

    RC_CHECK_TRUE(are_same_quads(lay_out(&fix->font, &none, text, &fix->arena), lay_out(&fix->font, &own, text, &fix->arena)));
    RC_CHECK_TRUE(rc_vec2f_is_equal(none.offset, own.offset));
}


// The scale is from the size a font was built for, whatever that is.
RC_TEST_STEP(text, a_font_of_another_size_scales_from_that, fix)
{
    rc_font font = make_font(20.0f, (rc_view_codepoint_range) {0}, &fix->arena, fix->scratch);
    rc_text_pen pen = pen_of(40.0f);
    rc_text_quad quad = rc_view_text_quad_get(lay_out(&font, &pen, RC_STR("R"), &fix->arena), 0);
    rc_font_quad source = rc_view_font_quad_get(rc_font_quads(&font, rc_font_find(&font, 'R')), 0);

    RC_CHECK(pen.offset.x, ==, advance_of(&font, 'R') * 2.0f);
    RC_CHECK(rc_box2f_size(quad.box).x, ==, rc_box2f_size(source.box).x * 2.0f);
    RC_CHECK(rc_box2f_size(quad.box).y, ==, rc_box2f_size(source.box).y * 2.0f);
}


// ---- lines ----

// A newline goes back to where the first line started, and down by the line's height.
RC_TEST_STEP(text, a_newline_starts_the_next_line, fix)
{
    rc_text_pen pen = pen_of(16.0f);
    rc_view_text_quad quads = lay_out(&fix->font, &pen, RC_STR("H\nH"), &fix->arena);
    rc_box2f first = rc_view_text_quad_get(quads, 0).box;
    rc_box2f second = rc_view_text_quad_get(quads, 1).box;

    RC_CHECK(quads.num, ==, 2u);
    RC_CHECK(rc_box2f_min(second).x, ==, rc_box2f_min(first).x);
    RC_CHECK_TRUE(is_near(rc_box2f_min(second).y - rc_box2f_min(first).y, line_height(&fix->font) * 0.5f));
    RC_CHECK(pen.offset.x, ==, advance_of(&fix->font, 'H') * 0.5f);
    RC_CHECK(pen.offset.y, ==, line_height(&fix->font) * 0.5f);
}


// A font's line gap goes between lines, and not above the first or below the last. Roboto has none.
RC_TEST_STEP(text, a_line_gap_goes_between_lines, fix)
{
    rc_font gapped = fix->font;
    rc_text_pen pen = pen_of(64.0f);

    gapped.line_gap = 10.0f;
    lay_out(&gapped, &pen, RC_STR("\n"), &fix->arena);

    rc_box2f bounds = rc_text_bounds(&gapped, RC_STR("\n"), 64.0f);

    RC_CHECK_TRUE(is_near(pen.offset.y, (gapped.ascent + gapped.descent + 10.0f) * 2.0f));
    RC_CHECK_TRUE(is_near(rc_box2f_min(bounds).y, gapped.ascent * -2.0f));
    RC_CHECK_TRUE(is_near(rc_box2f_max(bounds).y, pen.offset.y + gapped.descent * 2.0f));
}


// Lines end the same with a carriage return before the newline or without, and one elsewhere does
// nothing at all.
RC_TEST_STEP(text, carriage_returns_do_nothing, fix)
{
    rc_text_pen with = pen_of(16.0f);
    rc_text_pen without = pen_of(16.0f);
    rc_view_text_quad a = lay_out(&fix->font, &with, RC_STR("one\r\nt\rwo\r\n"), &fix->arena);
    rc_view_text_quad b = lay_out(&fix->font, &without, RC_STR("one\ntwo\n"), &fix->arena);

    RC_CHECK_TRUE(are_same_quads(a, b));
    RC_CHECK_TRUE(rc_vec2f_is_equal(with.offset, without.offset));
}


// Text in pieces is laid out as it is whole, whichever characters it is cut between, after what is
// in the array.
RC_TEST_STEP(text, strings_carry_on_from_each_other, fix)
{
    rc_str text = RC_STR("Carry on,\nand on");
    rc_text_pen whole_pen = pen_of(20.0f);
    rc_view_text_quad whole = lay_out(&fix->font, &whole_pen, text, &fix->arena);

    for (uint32_t cut = 0; cut <= text.len; cut++) {
        rc_array_text_quad quads = {0};
        rc_text_pen pen = pen_of(20.0f);

        rc_text_append(&quads, &pen, &fix->font, rc_str_first(text, cut), &fix->arena);
        rc_text_append(&quads, &pen, &fix->font, rc_str_drop_first(text, cut), &fix->arena);

        RC_CHECK_TRUE(are_same_quads(quads.view, whole));
        RC_CHECK_TRUE(rc_vec2f_is_equal(pen.offset, whole_pen.offset));
    }
}


// A pen's size, colour and thickening can change along a line: the baseline stays, what was written
// is left as it was, and a newline goes down by the size the pen has then.
RC_TEST_STEP(text, a_pen_can_change_along_a_line, fix)
{
    rc_array_text_quad quads = {0};
    rc_text_pen pen = pen_of(32.0f);

    rc_text_append(&quads, &pen, &fix->font, RC_STR("H"), &fix->arena);
    pen.size = 64.0f;
    pen.color = blue;
    pen.thickening = 0.75f;
    rc_text_append(&quads, &pen, &fix->font, RC_STR("H\n"), &fix->arena);

    rc_text_quad small = rc_array_text_quad_get(&quads, 0);
    rc_text_quad big = rc_array_text_quad_get(&quads, 1);
    float advance = advance_of(&fix->font, 'H');

    RC_CHECK(rc_box2f_max(small.box).y, ==, 50.5f + fix->font.spread);
    RC_CHECK(rc_box2f_max(big.box).y, ==, 50.5f + fix->font.spread * 2.0f);
    RC_CHECK(rc_box2f_min(big.box).x, >, 100.25f + advance - fix->font.spread * 2.0f);
    RC_CHECK(small.color.r, ==, 1.0f);
    RC_CHECK(big.color.b, ==, 1.0f);
    RC_CHECK(big.color.a, ==, 0.5f);
    RC_CHECK(small.thickening, ==, 0.0f);
    RC_CHECK(big.thickening, ==, 0.75f);
    RC_CHECK(pen.offset.x, ==, 0.0f);
    RC_CHECK(pen.offset.y, ==, line_height(&fix->font) * 2.0f);
}


// ---- characters the font lacks ----

// What the font has no glyph for, a tab here, draws as .notdef, and moves the pen on by it.
RC_TEST_STEP(text, a_missing_character_draws_as_notdef, fix)
{
    rc_text_pen pen = pen_of(32.0f);
    rc_view_text_quad quads = lay_out(&fix->font, &pen, RC_STR("\t"), &fix->arena);
    rc_font_quad notdef = rc_view_font_quad_get(rc_font_quads(&fix->font, 0), 0);

    RC_CHECK(rc_font_find(&fix->font, CODEPOINT_TAB), ==, 0u);
    RC_CHECK(quads.num, ==, 1u);
    RC_CHECK(rc_box2f_min(rc_view_text_quad_get(quads, 0).texels).x, ==, (float)rc_box2i_min(notdef.texels).x);
    RC_CHECK(rc_box2f_min(rc_view_text_quad_get(quads, 0).texels).y, ==, (float)rc_box2i_min(notdef.texels).y);
    RC_CHECK(pen.offset.x, ==, rc_view_font_glyph_get(fix->font.glyphs, 0).advance);
}


// A tab draws as Roboto's own glyph for it, which is blank, in a font built with that.
RC_TEST_STEP(text, a_tab_the_font_has_draws_as_its_glyph, fix)
{
    static const rc_codepoint_range tab[] = {{CODEPOINT_TAB, CODEPOINT_TAB}};
    rc_font font = make_font(32.0f, (rc_view_codepoint_range) RC_VIEW(tab), &fix->arena, fix->scratch);
    rc_text_pen pen = pen_of(32.0f);

    RC_CHECK(rc_font_find(&font, CODEPOINT_TAB), ==, 1u);
    RC_CHECK(lay_out(&font, &pen, RC_STR("\t"), &fix->arena).num, ==, 0u);
    RC_CHECK(pen.offset.x, ==, advance_of(&font, CODEPOINT_TAB));
}


// Each malformed part of a string draws as the replacement character, and the rest as it should.
RC_TEST_STEP(text, malformed_text_draws_as_the_replacement_character, fix)
{
    rc_text_pen broken = pen_of(32.0f);
    rc_text_pen mended = pen_of(32.0f);
    rc_view_text_quad a = lay_out(&fix->font, &broken, RC_STR("a\xff" "b\xe2\x82"), &fix->arena);
    rc_view_text_quad b = lay_out(&fix->font, &mended, RC_STR(u8"a\ufffdb\ufffd"), &fix->arena);

    RC_CHECK(rc_font_find(&fix->font, RC_CODEPOINT_REPLACEMENT), !=, 0u);
    RC_CHECK(b.num, >=, 4u);
    RC_CHECK_TRUE(are_same_texels(a, b));
    RC_CHECK_TRUE(rc_vec2f_is_equal(broken.offset, mended.offset));
    RC_CHECK(rc_box2f_size(rc_text_bounds(&fix->font, RC_STR("a\xff" "b\xe2\x82"), 32.0f)).x, ==, mended.offset.x);
}


// A font of {0}, as one that failed to build is, draws nothing and leaves the pen alone.
RC_TEST_STEP(text, a_font_of_nothing_draws_nothing, fix)
{
    rc_font none = {0};
    rc_text_pen pen = pen_of(32.0f);
    rc_view_text_quad quads = lay_out(&none, &pen, RC_STR("Hello\nthere"), &fix->arena);

    RC_CHECK(quads.num, ==, 0u);
    RC_CHECK_TRUE(rc_vec2f_is_equal(pen.offset, rc_vec2f_make_zero()));
    RC_CHECK_TRUE(rc_box2f_is_equal(rc_text_bounds(&none, RC_STR("Hello"), 32.0f), (rc_box2f) {0}));
}


// ---- bounds ----

// Bounds are as wide as the widest line, wherever it comes, and go from the first line's ascent to
// the last one's descent, at the size asked for.
RC_TEST_STEP(text, bounds_hold_every_line, fix)
{
    rc_text_pen pen = pen_of(64.0f);
    rc_box2f bounds = rc_text_bounds(&fix->font, RC_STR("a\nwidest line\nbc"), 64.0f);

    lay_out(&fix->font, &pen, RC_STR("widest line"), &fix->arena);

    RC_CHECK(rc_box2f_min(bounds).x, ==, 0.0f);
    RC_CHECK(rc_box2f_min(bounds).y, ==, fix->font.ascent * -2.0f);
    RC_CHECK(rc_box2f_max(bounds).x, ==, pen.offset.x);
    RC_CHECK_TRUE(is_near(rc_box2f_max(bounds).y, (line_height(&fix->font) * 2.0f + fix->font.descent) * 2.0f));
}


// No text is a line of no width, a newline at the end starts another line, and spaces there count.
RC_TEST_STEP(text, bounds_count_what_cannot_be_seen, fix)
{
    const rc_font *font = &fix->font;
    rc_box2f empty = rc_text_bounds(font, RC_STR(""), 0.0f);
    rc_box2f ended = rc_text_bounds(font, RC_STR("a\n"), 0.0f);
    rc_box2f spaced = rc_text_bounds(font, RC_STR("a  "), 0.0f);

    RC_CHECK(rc_box2f_size(empty).x, ==, 0.0f);
    RC_CHECK(rc_box2f_min(empty).y, ==, -font->ascent);
    RC_CHECK(rc_box2f_max(empty).y, ==, font->descent);
    RC_CHECK(rc_box2f_max(ended).x, ==, advance_of(font, 'a'));
    RC_CHECK(rc_box2f_max(ended).y, ==, line_height(font) + font->descent);
    RC_CHECK(rc_box2f_max(spaced).x, ==, advance_of(font, 'a') + advance_of(font, ' ') + advance_of(font, ' '));
}
