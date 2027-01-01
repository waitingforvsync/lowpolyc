// status.c
//
// The line of text in the window's bottom left corner.

#include "status.h"

#include "richc/font/roboto.h"
#include "richc/mstr.h"

enum {
    STATUS_BUILT_SIZE = 32,   // pixels per em: text is best built at 32 or more, and drawn smaller
    STATUS_SIZE = 16,
    STATUS_MARGIN = 12        // pixels
};

static const rc_gfx_color status_colour = {.r = 0.4f, .g = 0.4f, .b = 0.4f, .a = 1.0f};


status status_make(uint8_t format, rc_arena *arena, rc_arena scratch)
{
    RC_ASSERT(!rc_arena_is_same(arena, &scratch));

    rc_font_desc desc = {.size = STATUS_BUILT_SIZE};
    rc_font_result built = rc_font_make(rc_font_roboto(), &desc, arena, scratch);

    // The font is built in, so it can only fail if richc is broken
    RC_PANIC(built.error == RC_FONT_ERROR_NONE);

    rc_text_renderer renderer = rc_text_renderer_make(&built.font, built.atlas, format);

    // The atlas is on the GPU now
    rc_arena_restore(arena, built.atlas_mark);
    return (status) {.font = built.font, .renderer = renderer};
}


// What the line says: "1280 x 720, rendered in 12 us", or just the size if render_time is 0.
static rc_str status_text(rc_vec2i size, uint64_t render_time, rc_arena *arena)
{
    rc_mstr text = rc_mstr_make(64, arena);

    rc_mstr_append_i32(&text, size.x, arena);
    rc_mstr_append(&text, RC_STR(" x "), arena);
    rc_mstr_append_i32(&text, size.y, arena);

    if (render_time > 0) {
        rc_mstr_append(&text, RC_STR(", rendered in "), arena);
        rc_mstr_append_u64(&text, (render_time + 500) / 1000, arena);
        rc_mstr_append(&text, RC_STR(" us"), arena);
    }

    return text.view;
}


// Where a pen starts to write text in the bottom left corner of a window of size pixels.
static rc_vec2f status_origin(const rc_font *font, rc_str text, rc_vec2i size)
{
    float bottom = rc_box2f_max(rc_text_bounds(font, text, STATUS_SIZE)).y;

    return rc_vec2f_make(STATUS_MARGIN, (float)(size.y - STATUS_MARGIN) - bottom);
}


void status_draw(status *s, rc_gfx_render_pass pass, rc_vec2i size, uint64_t render_time, rc_arena scratch)
{
    rc_str text = status_text(size, render_time, &scratch);
    rc_array_text_quad quads = rc_array_text_quad_make(text.len, &scratch);
    rc_text_pen pen = {.origin = status_origin(&s->font, text, size), .size = STATUS_SIZE, .color = status_colour};

    rc_text_append(&quads, &pen, &s->font, text, &scratch);
    rc_text_renderer_draw(&s->renderer, pass, quads.view, size);
}


#ifdef LOWPOLY_TESTS

#include "richc/test.h"


RC_TEST(status, says_the_size_and_the_time)
{
    rc_arena arena = rc_arena_make_default();

    RC_CHECK_TRUE(rc_str_is_equal(status_text(rc_vec2i_make(1280, 720), 0, &arena), RC_STR("1280 x 720")));
    RC_CHECK_TRUE(rc_str_is_equal(status_text(rc_vec2i_make(1280, 720), 12499, &arena), RC_STR("1280 x 720, rendered in 12 us")));
    RC_CHECK_TRUE(rc_str_is_equal(status_text(rc_vec2i_make(9, 8), 12345678, &arena), RC_STR("9 x 8, rendered in 12346 us")));
    RC_CHECK_TRUE(rc_str_is_equal(status_text(rc_vec2i_make(9, 8), 1, &arena), RC_STR("9 x 8, rendered in 0 us")));
    rc_arena_release(&arena);
}


RC_TEST(status, sits_above_the_bottom_margin)
{
    rc_arena arena = rc_arena_make_default();
    rc_arena scratch = rc_arena_make_default();
    rc_font_desc desc = {.size = STATUS_BUILT_SIZE};
    rc_font font = rc_font_make(rc_font_roboto(), &desc, &arena, scratch).font;

    // A font that failed to build would pass what follows
    RC_CHECK(font.descent, >, 0.0f);

    rc_vec2f origin = status_origin(&font, RC_STR("gap"), rc_vec2i_make(640, 480));

    RC_CHECK(origin.x, ==, 12.0f);
    RC_CHECK(origin.y + font.descent * 0.5f, ==, 468.0f);
    rc_arena_release(&scratch);
    rc_arena_release(&arena);
}

#endif
