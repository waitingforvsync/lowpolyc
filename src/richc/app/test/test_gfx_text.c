// test_gfx_text.c
//
// Pixel tests for drawing text (richc/gfx/text.h), on a device with no window
// (src/gfx/headless.h). As in test_gfx.c, they draw to the surface and read its pixels back, and
// skip where there is no GL.
//
// Glyphs are checked against a picture of them made here, every pixel sampling the font's atlas and
// blending as the shader and pipeline should. What doesn't turn on a glyph's shape is checked with
// an atlas that is wholly inside an outline, whose quads are solid boxes.

#include "gfx_test.h"

#include "gfx/headless.h"
#include "gfx/recorded.h"
#include "richc/font/roboto.h"
#include "richc/gfx/text.h"
#include "richc/test.h"

static const rc_gfx_color backdrop = {0.2f, 0.4f, 0.6f, 1.0f};
static const rc_gfx_color opaque_red = {1.0f, 0.0f, 0.0f, 1.0f};
static const rc_gfx_color opaque_blue = {0.0f, 0.0f, 1.0f, 1.0f};
static const rc_gfx_color faint_orange = {1.0f, 0.5f, 0.0f, 0.75f};

RC_TEST_GROUP_DATA(gfx_text) {
    rc_arena arena;
    rc_arena scratch;
};


RC_TEST_GROUP_INIT(gfx_text, fix)
{
    if (!rc_gfx_init_headless(rc_vec2i_make(SIZE, SIZE))) {
        rc_test_skip(RC_STR("no GL to draw with here"));
    }

    fix->arena = rc_arena_make_default();
    fix->scratch = rc_arena_make_default();
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .view_formats = {RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB}
    });
}


RC_TEST_GROUP_DEINIT(gfx_text, fix)
{
    rc_arena_release(&fix->scratch);
    rc_arena_release(&fix->arena);
    rc_gfx_deinit();
}


// ---- fonts ----

// Roboto's ASCII at size pixels per em, with its atlas.
static rc_font_result roboto(float size, rc_arena *arena, rc_arena scratch)
{
    rc_font_desc desc = {.size = size};
    rc_font_result built = rc_font_make(rc_font_roboto(), &desc, arena, scratch);

    RC_CHECK(built.error, ==, (uint8_t)RC_FONT_ERROR_NONE);
    return built;
}


// A font of no glyphs, whose atlas is all texel: 255 is well inside an outline, and 0 well outside.
static rc_font_result plain_font(uint8_t texel, rc_arena *arena)
{
    rc_vec2i size = rc_vec2i_make(32, 32);
    rc_image atlas = rc_image_make(size, RC_PIXEL_FORMAT_R8, arena);

    rc_memset(atlas.pixels.data, texel, atlas.pixels.num);
    return (rc_font_result) {.font = {.size = 32.0f, .spread = 4.0f, .atlas_size = size}, .atlas = atlas};
}


// A renderer for built, drawing to the surface seen as format.
static rc_text_renderer renderer_of(rc_font_result built, uint8_t format)
{
    return rc_text_renderer_make(&built.font, built.atlas, format);
}


// The quads for text in font from origin, size pixels per em.
static rc_view_text_quad lay_out(const rc_font *font, rc_str text, rc_vec2f origin, float size, rc_arena *arena)
{
    rc_array_text_quad quads = rc_array_text_quad_make(16, arena);
    rc_text_pen pen = {.origin = origin, .size = size, .color = faint_orange};

    rc_text_append(&quads, &pen, font, text, arena);
    return quads.view;
}


// A quad showing all of a plain font's atlas in the square of side from (x, y).
static rc_text_quad square(float x, float y, float side, rc_gfx_color color)
{
    return (rc_text_quad) {
        .box = rc_box2f_make_pos_size(rc_vec2f_make(x, y), rc_vec2f_make(side, side)),
        .texels = rc_box2f_make_pos_size(rc_vec2f_make_zero(), rc_vec2f_make(32.0f, 32.0f)),
        .color = color
    };
}


// ---- drawing ----

// Start a pass on the surface, seen as format, which it clears to the backdrop first if it is to.
static rc_gfx_render_pass begin(rc_gfx_command_encoder encoder, uint8_t format, bool cleared)
{
    rc_gfx_texture_view_desc view = {.format = format};

    return rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{
            .view = rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), &view),
            .clear_value = backdrop,
            .load_op = cleared ? RC_GFX_LOAD_OP_CLEAR : RC_GFX_LOAD_OP_LOAD
        }}
    });
}


// Submit a pass that draws quads with renderer on the surface, size units across, seen as format,
// clearing it first if it is to.
static void draw(rc_text_renderer *renderer, rc_view_text_quad quads, int32_t size, uint8_t format, bool cleared)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin(encoder, format, cleared);

    rc_text_renderer_draw(renderer, pass, quads, rc_vec2i_make(size, size));
    rc_gfx_render_pass_end(pass);
    submit(encoder);
}


// The surface, cleared to the backdrop, then drawn on with renderer.
static rc_image drawn(rc_text_renderer *renderer, rc_view_text_quad quads, rc_arena *arena)
{
    draw(renderer, quads, SIZE, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    return rc_gfx_read_surface(arena);
}


// ---- what it should look like ----

// A picture of the surface as colours, before they are rounded.
typedef struct picture {
    rc_gfx_color pixels[SIZE][SIZE];
} picture;

// a and b blended, share of b.
static float mix(float a, float b, float share)
{
    return a + (b - a) * share;
}


// color as an image holds it.
static rc_vec4f bytes_of(rc_gfx_color color)
{
    return rc_vec4f_make(color.r * 255.0f, color.g * 255.0f, color.b * 255.0f, color.a * 255.0f);
}


// A picture of the backdrop.
static picture *picture_make(rc_arena *arena)
{
    picture *p = rc_arena_alloc(arena, sizeof(picture));

    for (uint32_t y = 0; y < SIZE; y++) {
        for (uint32_t x = 0; x < SIZE; x++) {
            p->pixels[y][x] = backdrop;
        }
    }

    return p;
}


// The texel of atlas at (x, y), or its nearest, from 0 to 1.
static float texel_at(rc_image atlas, float x, float y)
{
    rc_vec2i last = rc_vec2i_make(atlas.size.x - 1, atlas.size.y - 1);
    rc_vec2i at = rc_vec2i_component_min(rc_vec2i_component_max(rc_vec2i_make((int32_t)x, (int32_t)y), rc_vec2i_make(0, 0)), last);

    return (float)(rc_image_get(atlas, at) & 255u) / 255.0f;
}


// atlas at a position in texels, blended from the four whose centres are around it.
static float sampled(rc_image atlas, rc_vec2f at)
{
    float left = rc_floor_f32(at.x - 0.5f);
    float top = rc_floor_f32(at.y - 0.5f);
    float right_share = at.x - 0.5f - left;
    float bottom_share = at.y - 0.5f - top;
    float upper = mix(texel_at(atlas, left, top), texel_at(atlas, left + 1.0f, top), right_share);
    float lower = mix(texel_at(atlas, left, top + 1.0f), texel_at(atlas, left + 1.0f, top + 1.0f), right_share);

    return mix(upper, lower, bottom_share);
}


// How much of the pixel whose centre is at, which is in quad, the glyph covers, thickened as quad
// says. Stretched, a pixel is as wide as the root mean square of its sides, in texels.
static float coverage(rc_font_result built, rc_text_quad quad, rc_vec2f at)
{
    rc_vec2f box = rc_box2f_size(quad.box);
    rc_vec2f texels = rc_box2f_size(quad.texels);
    rc_vec2f scale = rc_vec2f_make(texels.x / box.x, texels.y / box.y);
    float texels_per_pixel = rc_sqrt_f32(rc_vec2f_lengthsqr(scale) * 0.5f);
    rc_vec2f from_corner = rc_vec2f_component_mul(rc_vec2f_sub(at, rc_box2f_min(quad.box)), scale);
    float value = sampled(built.atlas, rc_vec2f_add(rc_box2f_min(quad.texels), from_corner));
    float distance = (value * 2.0f - 1.0f) * built.font.spread;
    float covered = rc_min_f32(rc_max_f32(distance / texels_per_pixel + 0.5f, 0.0f), 1.0f);

    return mix(covered, 1.0f - rc_pow_f32(1.0f - covered, 2.2f), quad.thickening);
}


// under with color over it, as much as share of it.
static rc_gfx_color blended(rc_gfx_color under, rc_gfx_color color, float share)
{
    float alpha = color.a * share;

    return (rc_gfx_color) {
        mix(under.r, color.r, alpha),
        mix(under.g, color.g, alpha),
        mix(under.b, color.b, alpha),
        alpha + under.a * (1.0f - alpha)
    };
}


// Draw quads on p, each over the last, in the font they were laid out with.
static void paint(picture *p, rc_font_result built, rc_view_text_quad quads)
{
    for (uint32_t i = 0; i < quads.num; i++) {
        rc_text_quad quad = rc_view_text_quad_get(quads, i);

        for (uint32_t y = 0; y < SIZE; y++) {
            for (uint32_t x = 0; x < SIZE; x++) {
                rc_vec2f centre = rc_vec2f_make((float)x + 0.5f, (float)y + 0.5f);

                if (rc_box2f_contains_point(quad.box, centre)) {
                    p->pixels[y][x] = blended(p->pixels[y][x], quad.color, coverage(built, quad, centre));
                }
            }
        }
    }
}


// The most any channel of any pixel of image differs from p, in bytes' steps.
static float worst_difference(rc_image image, const picture *p)
{
    float worst = 0.0f;

    for (uint32_t y = 0; y < SIZE; y++) {
        for (uint32_t x = 0; x < SIZE; x++) {
            rc_vec4f expected = bytes_of(p->pixels[y][x]);
            rc_vec4f actual = pixel(image, (int32_t)x, (int32_t)y);

            worst = rc_max_f32(worst, rc_abs_f32(actual.x - expected.x));
            worst = rc_max_f32(worst, rc_abs_f32(actual.y - expected.y));
            worst = rc_max_f32(worst, rc_abs_f32(actual.z - expected.z));
            worst = rc_max_f32(worst, rc_abs_f32(actual.w - expected.w));
        }
    }

    return worst;
}


// How many of image's pixels aren't the backdrop.
static uint32_t pixels_drawn(rc_image image)
{
    uint32_t count = 0;

    for (int32_t y = 0; y < SIZE; y++) {
        for (int32_t x = 0; x < SIZE; x++) {
            count += rc_vec4f_is_equal(pixel(image, x, y), bytes_of(backdrop)) ? 0u : 1u;
        }
    }

    return count;
}


// Check that image is as p, drawn at scale times the size font was built for. Some renderers round
// what they sample to 8 bits, and may round it the other way, so that is allowed: a step of the
// atlas's 255, across both sides of the spread, as a share of a pixel. One more is for the target's
// own rounding.
static void check_picture(rc_image image, const picture *p, const rc_font *font, float scale)
{
    RC_CHECK(worst_difference(image, p), <=, 2.0f * font->spread * scale + 1.0f);
}


// v rounded down to sixteenths of a pixel.
static rc_vec2f snapped(rc_vec2f v)
{
    return rc_vec2f_scalar_div(rc_vec2f_component_floor(rc_vec2f_scalar_mul(v, 16.0f)), 16.0f);
}


// quads with their corners on sixteenths of a pixel. GL promises no finer, and a renderer that
// rounds them there moves the glyph, which shows the more the smaller it is.
static rc_view_text_quad snap_corners(rc_view_text_quad quads, rc_arena *arena)
{
    rc_array_text_quad moved = rc_array_text_quad_make(quads.num, arena);

    for (uint32_t i = 0; i < quads.num; i++) {
        rc_text_quad quad = rc_view_text_quad_get(quads, i);

        quad.box = rc_box2f_make(snapped(rc_box2f_min(quad.box)), snapped(rc_box2f_max(quad.box)));
        rc_array_text_quad_push(&moved, quad, arena);
    }

    return moved.view;
}


// Check that text drawn at size pixels per em from origin is as it should be, in a font built at
// 32.
static void check_text(rc_str text, rc_vec2f origin, float size, rc_arena *arena, rc_arena scratch)
{
    rc_font_result built = roboto(32.0f, arena, scratch);
    rc_view_text_quad quads = snap_corners(lay_out(&built.font, text, origin, size, arena), arena);
    rc_text_renderer renderer = renderer_of(built, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    picture *expected = picture_make(arena);
    rc_image actual = drawn(&renderer, quads, arena);

    paint(expected, built, quads);
    RC_CHECK(pixels_drawn(actual), >, 50u);
    check_picture(actual, expected, &built.font, size / 32.0f);
}


// ---- glyphs ----

// At the font's own size, on whole pixels, each pixel is a texel.
RC_TEST_STEP(gfx_text, glyphs_at_the_fonts_own_size, fix)
{
    check_text(RC_STR("Rg"), rc_vec2f_make(8.0f, 40.0f), 32.0f, &fix->arena, fix->scratch);
}


RC_TEST_STEP(gfx_text, glyphs_between_pixels, fix)
{
    check_text(RC_STR("Rg"), rc_vec2f_make(8.25f, 40.5f), 32.0f, &fix->arena, fix->scratch);
}


// Thickened, a pixel that is barely covered counts as 2.2 times as much, so a renderer's rounding
// does too.
RC_TEST_STEP(gfx_text, thickened_glyphs, fix)
{
    static const float thickenings[] = {0.5f, 1.0f};
    rc_font_result built = roboto(32.0f, &fix->arena, fix->scratch);
    rc_text_renderer renderer = renderer_of(built, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_array_text_quad quads = rc_array_text_quad_make(16, &fix->arena);
    rc_text_pen pen = {.origin = {4.0f, 28.0f}, .size = 32.0f, .color = faint_orange};

    for (uint32_t i = 0; i < RC_COUNT(thickenings); i++) {
        pen.thickening = thickenings[i];
        rc_text_append(&quads, &pen, &built.font, RC_STR("Rg\n"), &fix->arena);
    }

    rc_view_text_quad moved = snap_corners(quads.view, &fix->arena);
    picture *expected = picture_make(&fix->arena);

    paint(expected, built, moved);
    check_picture(drawn(&renderer, moved, &fix->arena), expected, &built.font, 2.2f);
}


// Bigger, edges stay a pixel wide, and do not blur as an image of the glyph would.
RC_TEST_STEP(gfx_text, glyphs_at_twice_the_size, fix)
{
    check_text(RC_STR("R"), rc_vec2f_make(8.0f, 56.0f), 64.0f, &fix->arena, fix->scratch);
}


RC_TEST_STEP(gfx_text, glyphs_at_half_the_size, fix)
{
    check_text(RC_STR("Rag\nbag"), rc_vec2f_make(8.0f, 24.0f), 16.0f, &fix->arena, fix->scratch);
}


// Almost as small as the distances reach, where a pixel is wider than one side of the spread.
RC_TEST_STEP(gfx_text, glyphs_at_a_sixth_of_the_size, fix)
{
    check_text(RC_STR("Rag bag Rag bag\nRag bag"), rc_vec2f_make(8.0f, 24.0f), 5.25f, &fix->arena, fix->scratch);
}


// What is outside an outline stays clear however small it is drawn, where a pixel covers far more
// texels than the distances reach.
RC_TEST_STEP(gfx_text, tiny_text_has_no_box_around_it, fix)
{
    rc_text_renderer renderer = renderer_of(plain_font(0, &fix->arena), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_text_quad quads[] = {square(10.0f, 10.0f, 2.0f, opaque_red), square(20.0f, 20.0f, 1.0f, opaque_red)};
    rc_image image = drawn(&renderer, (rc_view_text_quad) RC_VIEW(quads), &fix->arena);

    RC_CHECK(pixels_drawn(image), ==, 0u);
}


// ---- colours ----

// Through an sRGB view, white half over black is half as much light, which sRGB holds as 188.
RC_TEST_STEP(gfx_text, text_blends_in_linear_through_an_srgb_view, fix)
{
    rc_text_renderer renderer = renderer_of(plain_font(255, &fix->arena), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB);
    rc_text_quad quads[] = {
        square(0.0f, 0.0f, 32.0f, (rc_gfx_color) {0.0f, 0.0f, 0.0f, 1.0f}),
        square(0.0f, 0.0f, 32.0f, (rc_gfx_color) {1.0f, 1.0f, 1.0f, 0.5f})
    };

    draw(&renderer, (rc_view_text_quad) RC_VIEW(quads), SIZE, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB, true);
    check_close(pixel(rc_gfx_read_surface(&fix->arena), 16, 16), rc_vec4f_make(188.0f, 188.0f, 188.0f, 255.0f));
}


// What a pixel over half covered by black looks like on white, blending in linear. In an atlas of
// 128 every pixel is just inside an outline, and 0.516 covered. That leaves 0.484 of the light,
// which sRGB holds as 185, and not as 0.484 of white, 123. Wholly thickened it is nearly that, as
// near as a power of 2.2 comes to sRGB's curve; half thickened is half way between, in light.
RC_TEST_STEP(gfx_text, thickening_makes_half_covered_look_it, fix)
{
    uint8_t format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB;
    rc_text_renderer paper = renderer_of(plain_font(255, &fix->arena), format);
    rc_text_renderer edges = renderer_of(plain_font(128, &fix->arena), format);
    rc_text_quad sheet[] = {square(0.0f, 0.0f, 64.0f, (rc_gfx_color) {1.0f, 1.0f, 1.0f, 1.0f})};
    rc_text_quad halves[] = {
        square(0.0f, 0.0f, 32.0f, (rc_gfx_color) {0.0f, 0.0f, 0.0f, 1.0f}),
        square(32.0f, 0.0f, 32.0f, (rc_gfx_color) {0.0f, 0.0f, 0.0f, 1.0f}),
        square(0.0f, 32.0f, 32.0f, (rc_gfx_color) {0.0f, 0.0f, 0.0f, 1.0f})
    };

    halves[1].thickening = 1.0f;
    halves[2].thickening = 0.5f;
    draw(&paper, (rc_view_text_quad) RC_VIEW(sheet), SIZE, format, true);
    draw(&edges, (rc_view_text_quad) RC_VIEW(halves), SIZE, format, false);

    rc_image image = rc_gfx_read_surface(&fix->arena);

    check_close(pixel(image, 16, 16), rc_vec4f_make(185.0f, 185.0f, 185.0f, 255.0f));
    check_close(pixel(image, 48, 16), rc_vec4f_make(124.0f, 124.0f, 124.0f, 255.0f));
    check_close(pixel(image, 16, 48), rc_vec4f_make(158.0f, 158.0f, 158.0f, 255.0f));
}


// Quads are drawn in order, each over the ones before.
RC_TEST_STEP(gfx_text, later_quads_go_over_earlier_ones, fix)
{
    rc_text_renderer renderer = renderer_of(plain_font(255, &fix->arena), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_text_quad quads[] = {square(0.0f, 0.0f, 32.0f, opaque_red), square(16.0f, 16.0f, 32.0f, opaque_blue)};
    rc_image image = drawn(&renderer, (rc_view_text_quad) RC_VIEW(quads), &fix->arena);

    check_close(pixel(image, 8, 8), red);
    check_close(pixel(image, 24, 24), blue);
    check_close(pixel(image, 40, 40), blue);
    check_close(pixel(image, 56, 8), bytes_of(backdrop));
}


// ---- passes ----

// size is how much of the quads' space the pass shows, whatever its own is in pixels.
RC_TEST_STEP(gfx_text, quads_can_be_in_units_of_two_pixels, fix)
{
    rc_font_result built = roboto(32.0f, &fix->arena, fix->scratch);
    rc_text_renderer renderer = renderer_of(built, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_view_text_quad units = lay_out(&built.font, RC_STR("R"), rc_vec2f_make(4.0f, 28.0f), 32.0f, &fix->arena);
    rc_view_text_quad pixels = lay_out(&built.font, RC_STR("R"), rc_vec2f_make(8.0f, 56.0f), 64.0f, &fix->arena);
    picture *expected = picture_make(&fix->arena);

    draw(&renderer, units, SIZE / 2, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    paint(expected, built, pixels);
    check_picture(rc_gfx_read_surface(&fix->arena), expected, &built.font, 2.0f);
}


// A size of other proportions than the pass's stretches what is drawn, here to twice as tall.
RC_TEST_STEP(gfx_text, text_can_be_stretched, fix)
{
    rc_font_result built = roboto(32.0f, &fix->arena, fix->scratch);
    rc_text_renderer renderer = renderer_of(built, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_view_text_quad quads = lay_out(&built.font, RC_STR("Rg"), rc_vec2f_make(8.0f, 24.0f), 24.0f, &fix->arena);
    rc_array_text_quad stretched = rc_array_text_quad_make(quads.num, &fix->arena);
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin(encoder, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    picture *expected = picture_make(&fix->arena);

    rc_text_renderer_draw(&renderer, pass, quads, rc_vec2i_make(SIZE, SIZE / 2));
    rc_gfx_render_pass_end(pass);
    submit(encoder);

    for (uint32_t i = 0; i < quads.num; i++) {
        rc_text_quad quad = rc_view_text_quad_get(quads, i);
        rc_vec2f taller = rc_vec2f_make(1.0f, 2.0f);
        rc_vec2f min = rc_vec2f_component_mul(rc_box2f_min(quad.box), taller);
        rc_vec2f max = rc_vec2f_component_mul(rc_box2f_max(quad.box), taller);

        rc_array_text_quad_push(&stretched, (rc_text_quad) {.box = rc_box2f_make(min, max), .texels = quad.texels, .color = quad.color},
                                &fix->arena);
    }

    paint(expected, built, stretched.view);
    check_picture(rc_gfx_read_surface(&fix->arena), expected, &built.font, 1.5f);
}


// Two fonts, a renderer and quads for each, draw in the one pass.
RC_TEST_STEP(gfx_text, two_fonts_draw_in_one_pass, fix)
{
    rc_font_result big = roboto(32.0f, &fix->arena, fix->scratch);
    rc_font_result small = roboto(16.0f, &fix->arena, fix->scratch);
    rc_view_text_quad big_quads = lay_out(&big.font, RC_STR("Big"), rc_vec2f_make(4.0f, 30.0f), 32.0f, &fix->arena);
    rc_view_text_quad small_quads = lay_out(&small.font, RC_STR("Small"), rc_vec2f_make(4.0f, 50.0f), 16.0f, &fix->arena);
    rc_text_renderer big_renderer = renderer_of(big, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_text_renderer small_renderer = renderer_of(small, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin(encoder, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    picture *expected = picture_make(&fix->arena);

    rc_text_renderer_draw(&big_renderer, pass, big_quads, rc_vec2i_make(SIZE, SIZE));
    rc_text_renderer_draw(&small_renderer, pass, small_quads, rc_vec2i_make(SIZE, SIZE));
    rc_gfx_render_pass_end(pass);
    submit(encoder);

    paint(expected, big, big_quads);
    paint(expected, small, small_quads);
    check_picture(rc_gfx_read_surface(&fix->arena), expected, &big.font, 1.0f);
}


// No quads draw nothing, even with a renderer whose last ones are yet to be submitted.
RC_TEST_STEP(gfx_text, no_quads_draw_nothing, fix)
{
    rc_text_renderer renderer = renderer_of(plain_font(255, &fix->arena), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_text_quad quads[] = {square(0.0f, 0.0f, 32.0f, opaque_red)};
    rc_vec2i size = rc_vec2i_make(SIZE, SIZE);
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin(encoder, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);

    rc_text_renderer_draw(&renderer, pass, (rc_view_text_quad) {0}, size);
    rc_text_renderer_draw(&renderer, pass, (rc_view_text_quad) RC_VIEW(quads), size);
    rc_text_renderer_draw(&renderer, pass, (rc_view_text_quad) {0}, size);
    rc_gfx_render_pass_end(pass);
    submit(encoder);

    RC_CHECK(pixels_drawn(rc_gfx_read_surface(&fix->arena)), ==, 32u * 32u);
}


// ---- frames ----

// What a renderer drew stays as it was when it draws again, once that is submitted, whether the
// new quads fit its buffer or need a bigger one.
RC_TEST_STEP(gfx_text, a_renderer_draws_again_after_a_submit, fix)
{
    enum { MANY = 3000 };

    rc_text_renderer renderer = renderer_of(plain_font(255, &fix->arena), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_text_quad first[] = {square(0.0f, 0.0f, 16.0f, opaque_red)};
    rc_text_quad second[] = {square(16.0f, 0.0f, 16.0f, opaque_blue)};
    rc_array_text_quad many = rc_array_text_quad_make(MANY, &fix->arena);

    // All in one place, but for the last
    for (uint32_t i = 0; i < MANY; i++) {
        rc_array_text_quad_push(&many, square(i < MANY - 1 ? 32.0f : 48.0f, 0.0f, 16.0f, opaque_red), &fix->arena);
    }

    draw(&renderer, (rc_view_text_quad) RC_VIEW(first), SIZE, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    draw(&renderer, (rc_view_text_quad) RC_VIEW(second), SIZE, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, false);
    draw(&renderer, many.view, SIZE, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, false);

    rc_image image = rc_gfx_read_surface(&fix->arena);

    check_close(pixel(image, 8, 8), red);
    check_close(pixel(image, 24, 8), blue);
    check_close(pixel(image, 40, 8), red);
    check_close(pixel(image, 56, 8), red);
    RC_CHECK(pixels_drawn(image), ==, 64u * 16u);
}


// A buffer is recorded from being set until all that set it is submitted, whichever encoder and
// pass it was in, which is how a renderer knows that it may not draw again yet.
RC_TEST_STEP(gfx_text, a_buffer_is_recorded_until_submitted, fix)
{
    rc_gfx_buffer buffer = rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {.size = 64, .usage = RC_GFX_BUFFER_USAGE_VERTEX});
    rc_gfx_command_encoder first = rc_gfx_command_encoder_make();
    rc_gfx_command_encoder second = rc_gfx_command_encoder_make();
    rc_gfx_render_pass first_pass = begin(first, 0, true);
    rc_gfx_render_pass second_pass = begin(second, 0, true);

    (void)fix;
    RC_CHECK_FALSE(rc_gfx_buffer_is_recorded(buffer));
    rc_gfx_render_pass_set_vertex_buffer(first_pass, 0, buffer, 0, 0);
    rc_gfx_render_pass_set_vertex_buffer(second_pass, 0, buffer, 0, 0);
    rc_gfx_render_pass_set_vertex_buffer(second_pass, 1, buffer, 16, 0);
    rc_gfx_render_pass_end(first_pass);
    rc_gfx_render_pass_end(second_pass);
    RC_CHECK_TRUE(rc_gfx_buffer_is_recorded(buffer));

    submit(second);
    RC_CHECK_TRUE(rc_gfx_buffer_is_recorded(buffer));
    submit(first);
    RC_CHECK_FALSE(rc_gfx_buffer_is_recorded(buffer));
}


// Releasing a renderer releases what it made, and one made after draws as it should.
RC_TEST_STEP(gfx_text, a_released_renderer_can_be_made_again, fix)
{
    rc_font_result plain = plain_font(255, &fix->arena);
    rc_text_renderer renderer = renderer_of(plain, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_text_quad quads[] = {square(0.0f, 0.0f, 32.0f, opaque_red)};

    draw(&renderer, (rc_view_text_quad) RC_VIEW(quads), SIZE, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    rc_text_renderer_release(&renderer);
    RC_CHECK_TRUE(rc_gfx_buffer_is_none(renderer.quads_));

    renderer = renderer_of(plain, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    check_close(pixel(drawn(&renderer, (rc_view_text_quad) RC_VIEW(quads), &fix->arena), 16, 16), red);
}
