// test_sdf.c
//
// Tests for the signed distance field rasteriser (src/font/sdf.h): squares and circles against
// their distances worked out here, the winding rule, outlines that meet rows and columns exactly
// at texel centres, edges beyond the image, sub-images, and Roboto's glyphs, whose fields were
// checked against a double precision brute force and FreeType's SDF renderer.

#include "font/sdf.h"

#include <float.h>

#include "richc/file.h"
#include "richc/hash.h"
#include "richc/test.h"

// Each test works in one arena, with another for scratch. Both start dirty, so a texel or a
// distance left unwritten shows.
RC_TEST_GROUP_DATA(sdf) {
    rc_arena arena;
    rc_arena scratch;
};


RC_TEST_GROUP_INIT(sdf, fix)
{
    enum { DIRTY_BYTES = 1 << 20 };

    fix->arena = rc_arena_make_default();
    fix->scratch = rc_arena_make_default();
    rc_memset(rc_arena_alloc(&fix->arena, DIRTY_BYTES), 0x5a, DIRTY_BYTES);
    rc_memset(rc_arena_alloc(&fix->scratch, DIRTY_BYTES), 0x5a, DIRTY_BYTES);
    rc_arena_reset(&fix->arena);
    rc_arena_reset(&fix->scratch);
}


RC_TEST_GROUP_DEINIT(sdf, fix)
{
    rc_arena_release(&fix->scratch);
    rc_arena_release(&fix->arena);
}


// ---- helpers ----

// The line from (x0, y0) to (x1, y1).
static rc_ttf_edge line(float x0, float y0, float x1, float y1)
{
    return (rc_ttf_edge) {.start = rc_vec2f_make(x0, y0), .end = rc_vec2f_make(x1, y1)};
}


// The curve from start to end through control.
static rc_ttf_edge curve(rc_vec2f start, rc_vec2f control, rc_vec2f end)
{
    return (rc_ttf_edge) {.start = start, .control = control, .end = end, .curved = true};
}


// Add the rectangle from min to max to edges, clockwise on screen, or anticlockwise if backwards.
static void add_rectangle(rc_array_ttf_edge *edges, rc_vec2f min, rc_vec2f max, bool backwards, rc_arena *arena)
{
    rc_ttf_edge sides[4] = {
        line(min.x, min.y, max.x, min.y),
        line(max.x, min.y, max.x, max.y),
        line(max.x, max.y, min.x, max.y),
        line(min.x, max.y, min.x, min.y)
    };

    for (uint32_t i = 0; i < RC_COUNT(sides); i++) {
        rc_ttf_edge side = sides[backwards ? RC_COUNT(sides) - 1 - i : i];
        rc_ttf_edge turned = {.start = side.end, .end = side.start};

        rc_array_ttf_edge_push(edges, backwards ? turned : side, arena);
    }
}


// The rectangle from min to max, clockwise on the screen.
static rc_view_ttf_edge rectangle(rc_vec2f min, rc_vec2f max, rc_arena *arena)
{
    rc_array_ttf_edge edges = {0};

    add_rectangle(&edges, min, max, false, arena);
    return edges.view;
}


// The point radius from centre at angle.
static rc_vec2f on_circle(rc_vec2f centre, float radius, float angle)
{
    return rc_vec2f_add(centre, rc_vec2f_scalar_mul(rc_vec2f_make_cossin(angle), radius));
}


// A circle about centre of radius, as eight curves, each with its control point where the tangents
// at its ends meet. The last ends where the first starts.
static rc_view_ttf_edge circle(rc_vec2f centre, float radius, rc_arena *arena)
{
    float eighth = rc_pi_f32() / 4.0f;
    float control_radius = radius / rc_cos_f32(eighth * 0.5f);
    rc_array_ttf_edge edges = {0};

    for (uint32_t i = 0; i < 8; i++) {
        float angle = eighth * (float)i;
        rc_vec2f start = on_circle(centre, radius, angle);
        rc_vec2f control = on_circle(centre, control_radius, angle + eighth * 0.5f);
        rc_vec2f end = i == 7 ? on_circle(centre, radius, 0.0f) : on_circle(centre, radius, angle + eighth);

        rc_array_ttf_edge_push(&edges, curve(start, control, end), arena);
    }

    return edges.view;
}


// edges, the other way round.
static rc_view_ttf_edge reversed(rc_view_ttf_edge edges, rc_arena *arena)
{
    rc_span_ttf_edge turned = rc_span_ttf_edge_make(edges.num, arena);

    for (uint32_t i = 0; i < edges.num; i++) {
        rc_ttf_edge edge = rc_view_ttf_edge_get(edges, edges.num - 1 - i);
        rc_ttf_edge turned_edge = {.start = edge.end, .control = edge.control, .end = edge.start, .curved = edge.curved};

        rc_span_ttf_edge_set(turned, i, turned_edge);
    }

    return turned.view;
}


// The field of edges in a new image of size.
static rc_image field(rc_view_ttf_edge edges, rc_vec2i size, float spread, rc_arena *arena, rc_arena scratch)
{
    rc_image image = rc_image_make(size, RC_PIXEL_FORMAT_R8, arena);

    rc_sdf_rasterise(image, edges, spread, scratch);
    return image;
}


// The byte of texel (x, y).
static uint32_t byte_at(rc_image image, int32_t x, int32_t y)
{
    return rc_image_get(image, rc_vec2i_make(x, y)) & 0xffu;
}


// The byte for a signed distance, as sdf.h describes it.
static uint32_t encoded(float distance, float spread)
{
    float value = 127.5f + 127.5f * distance / spread;

    return (uint32_t)rc_round_even_f32(rc_min_f32(rc_max_f32(value, 0.0f), 255.0f));
}


// The signed distance a byte holds, as a shader gets it back.
static float decoded(uint32_t byte, float spread)
{
    return (2.0f * (float)byte / 255.0f - 1.0f) * spread;
}


// The centre of texel (x, y).
static rc_vec2f centre_of(int32_t x, int32_t y)
{
    return rc_vec2f_make((float)x + 0.5f, (float)y + 0.5f);
}


// The signed distance from p to the rectangle from min to max.
static float rectangle_distance(rc_vec2f min, rc_vec2f max, rc_vec2f p)
{
    rc_vec2f below = rc_vec2f_sub(min, p);
    rc_vec2f above = rc_vec2f_sub(p, max);
    float inside = rc_min_f32(rc_min_f32(-below.x, -above.x), rc_min_f32(-below.y, -above.y));

    if (inside > 0.0f) {
        return inside;
    }

    return -rc_vec2f_length(rc_vec2f_component_max(rc_vec2f_component_max(below, above), rc_vec2f_make_zero()));
}


// The distance from p to the line from start to end.
static float line_distance(rc_vec2f start, rc_vec2f end, rc_vec2f p)
{
    rc_vec2f along = rc_vec2f_sub(end, start);
    float t = rc_vec2f_dot(rc_vec2f_sub(p, start), along) / rc_vec2f_lengthsqr(along);

    return rc_vec2f_length(rc_vec2f_sub(rc_vec2f_lerp(start, end, rc_min_f32(rc_max_f32(t, 0.0f), 1.0f)), p));
}


// The squared distance from p to the point of edge, a curve, at t.
static float curve_distance_sqr_at(rc_ttf_edge edge, rc_vec2f p, float t)
{
    rc_vec2f point = rc_vec2f_lerp(rc_vec2f_lerp(edge.start, edge.control, t), rc_vec2f_lerp(edge.control, edge.end, t), t);

    return rc_vec2f_lengthsqr(rc_vec2f_sub(point, p));
}


// Points sampled evenly along a curve, and the times the search between two of them narrows
enum {
    SAMPLES = 512,
    NARROWINGS = 40
};

// Of SAMPLES + 1 points evenly along edge, a curve, the one nearest p.
static uint32_t nearest_sample(rc_ttf_edge edge, rc_vec2f p)
{
    uint32_t nearest = 0;

    for (uint32_t sample = 1; sample <= SAMPLES; sample++) {
        float t = (float)sample / (float)SAMPLES;
        float nearest_t = (float)nearest / (float)SAMPLES;

        if (curve_distance_sqr_at(edge, p, t) < curve_distance_sqr_at(edge, p, nearest_t)) {
            nearest = sample;
        }
    }

    return nearest;
}


// The least squared distance from p to edge, a curve, between t0 and t1, where it has only the one
// least, by ternary search.
static float narrowed_distance_sqr(rc_ttf_edge edge, rc_vec2f p, float t0, float t1)
{
    for (uint32_t i = 0; i < NARROWINGS; i++) {
        float third = (t1 - t0) / 3.0f;

        if (curve_distance_sqr_at(edge, p, t0 + third) < curve_distance_sqr_at(edge, p, t1 - third)) {
            t1 -= third;
        }
        else {
            t0 += third;
        }
    }

    return curve_distance_sqr_at(edge, p, (t0 + t1) * 0.5f);
}


// The distance from p to edge, a curve: a brute force over points along it, then a search between
// the neighbours of the nearest. Neither works the way the rasteriser does.
static float sampled_distance(rc_ttf_edge edge, rc_vec2f p)
{
    float nearest = (float)nearest_sample(edge, p);
    float t0 = rc_max_f32(nearest - 1.0f, 0.0f) / (float)SAMPLES;
    float t1 = rc_min_f32(nearest + 1.0f, (float)SAMPLES) / (float)SAMPLES;

    return rc_sqrt_f32(narrowed_distance_sqr(edge, p, t0, t1));
}


// The distance from p to the nearest of edges, all curves, by sampled_distance.
static float sampled_distance_to_all(rc_view_ttf_edge edges, rc_vec2f p)
{
    float nearest = FLT_MAX;

    for (uint32_t i = 0; i < edges.num; i++) {
        nearest = rc_min_f32(nearest, sampled_distance(rc_view_ttf_edge_get(edges, i), p));
    }

    return nearest;
}


// Check that each texel of image is within a byte of distance's for its centre, signed.
static void check_rectangle_field(rc_image image, rc_vec2f min, rc_vec2f max, float spread)
{
    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            uint32_t expected = encoded(rectangle_distance(min, max, centre_of(x, y)), spread);

            RC_CHECK(byte_at(image, x, y), <=, expected + 1);
            RC_CHECK(byte_at(image, x, y) + 1, >=, expected);
        }
    }
}


// Check that each texel of image is as far as it should be from the curve and the line closing
// it, to within a byte's worth of distance, whichever side it is.
static void check_curve_field(rc_image image, rc_ttf_edge edge, float spread)
{
    float byte_step = 2.0f * spread / 255.0f;

    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            rc_vec2f p = centre_of(x, y);
            float distance = rc_min_f32(sampled_distance(edge, p), line_distance(edge.end, edge.start, p));

            RC_CHECK(rc_abs_f32(rc_abs_f32(decoded(byte_at(image, x, y), spread)) - rc_min_f32(distance, spread)), <=, byte_step);
        }
    }
}


// True if every texel of image is byte.
static bool is_all(rc_image image, uint32_t byte)
{
    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            if (byte_at(image, x, y) != byte) {
                return false;
            }
        }
    }

    return true;
}


// True if a and b hold the same bytes.
static bool is_same(rc_image a, rc_image b)
{
    if (!rc_vec2i_is_equal(a.size, b.size)) {
        return false;
    }

    for (int32_t y = 0; y < a.size.y; y++) {
        for (int32_t x = 0; x < a.size.x; x++) {
            if (byte_at(a, x, y) != byte_at(b, x, y)) {
                return false;
            }
        }
    }

    return true;
}


// True if row y of image is outside the outline at every texel.
static bool is_row_outside(rc_image image, int32_t y)
{
    for (int32_t x = 0; x < image.size.x; x++) {
        if (byte_at(image, x, y) >= 128) {
            return false;
        }
    }

    return true;
}


// Roboto's bytes, or {0} if they can't be loaded.
static rc_view_bytes load_roboto(rc_arena *arena)
{
    rc_file_load_binary_result loaded = rc_file_load_binary(RC_STR("data/fonts/Roboto-Regular.ttf"), 0, arena);

    return loaded.error == RC_FILE_ERROR_NONE ? loaded.contents.view : (rc_view_bytes) {0};
}


// The outline of glyph under transform, which must have no error.
static rc_ttf_outline_result outline_of(const rc_ttf *ttf, uint32_t glyph, rc_mat23f transform, rc_arena *arena, rc_arena scratch)
{
    rc_ttf_outline_result outline = rc_ttf_outline(ttf, glyph, transform, arena, scratch);

    RC_CHECK(outline.error, ==, (uint8_t)RC_TTF_ERROR_NONE);
    return outline;
}


// The field of glyph, scaled with y down and moved by whole texels to leave the spread round it.
static rc_image glyph_field(const rc_ttf *ttf, uint32_t glyph, float scale, float spread, rc_arena *arena, rc_arena scratch)
{
    rc_mat22f flip = rc_mat22f_make(rc_vec2f_make(scale, 0.0f), rc_vec2f_make(0.0f, -scale));
    rc_box2f bounds = outline_of(ttf, glyph, rc_mat23f_make(flip, rc_vec2f_make_zero()), arena, scratch).bounds;
    rc_vec2f min = rc_vec2f_component_floor(rc_box2f_min(bounds));
    rc_vec2f max = rc_vec2f_component_ceil(rc_box2f_max(bounds));
    rc_vec2f margin = rc_vec2f_make(spread, spread);
    rc_ttf_outline_result moved = outline_of(ttf, glyph, rc_mat23f_make(flip, rc_vec2f_sub(margin, min)), arena, scratch);
    rc_vec2f size = rc_vec2f_add3(rc_vec2f_sub(max, min), margin, margin);

    return field(moved.edges, rc_vec2i_make((int32_t)size.x, (int32_t)size.y), spread, arena, scratch);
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


// ---- distances ----

// Each texel of a square, inside and out, against its distance worked out here. A texel's byte can
// be one off where the two round a distance to opposite sides of a half.
RC_TEST_STEP(sdf, a_square_has_its_distances, fix)
{
    rc_vec2f min = rc_vec2f_make(5.0f, 6.0f);
    rc_vec2f max = rc_vec2f_make(17.0f, 15.0f);
    float spread = 4.0f;
    rc_image image = field(rectangle(min, max, &fix->arena), rc_vec2i_make(24, 22), spread, &fix->arena, fix->scratch);

    check_rectangle_field(image, min, max, spread);
    RC_CHECK(byte_at(image, 0, 0), ==, 0u);
    RC_CHECK(byte_at(image, 11, 10), ==, 255u);
}


// A circle of curves, against the distance to many points along them, and its sign against the
// circle the curves are close to: at most 0.3% of the radius out, so a tenth of a texel here.
RC_TEST_STEP(sdf, a_circle_has_its_distances, fix)
{
    rc_vec2f centre = rc_vec2f_make(13.3f, 12.6f);
    float radius = 8.7f;
    float spread = 3.0f;
    float byte_step = 2.0f * spread / 255.0f;
    rc_view_ttf_edge edges = circle(centre, radius, &fix->arena);
    rc_image image = field(edges, rc_vec2i_make(27, 26), spread, &fix->arena, fix->scratch);

    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            rc_vec2f p = centre_of(x, y);
            float distance = rc_min_f32(sampled_distance_to_all(edges, p), spread);
            float beyond_circle = rc_vec2f_length(rc_vec2f_sub(p, centre)) - radius;
            float decoded_distance = decoded(byte_at(image, x, y), spread);

            RC_CHECK(rc_abs_f32(rc_abs_f32(decoded_distance) - distance), <=, byte_step);
            RC_CHECK_TRUE(rc_abs_f32(beyond_circle) < 0.1f || (decoded_distance > 0.0f) == (beyond_circle < 0.0f));
        }
    }
}


// An arch, a curve whose control point is far from the line between its ends, which closes it. The
// curve reaches well beyond the box of its ends.
RC_TEST_STEP(sdf, an_arch_has_its_distances, fix)
{
    rc_ttf_edge arch = curve(rc_vec2f_make(2.0f, 13.0f), rc_vec2f_make(8.0f, 0.0f), rc_vec2f_make(14.0f, 13.0f));
    rc_ttf_edge edges[2] = {arch, line(14.0f, 13.0f, 2.0f, 13.0f)};
    rc_image image = field(rc_view_ttf_edge_from_ptr(edges, RC_COUNT(edges)), rc_vec2i_make(16, 16), 3.0f, &fix->arena, fix->scratch);

    check_curve_field(image, arch, 3.0f);
}


// A long, gentle curve, where the distance cubic's roots come out a little wrong, so need refining.
// These numbers are where the cubic alone was a fifth of a texel too far.
RC_TEST_STEP(sdf, a_long_curve_has_its_distances, fix)
{
    rc_vec2f start = rc_vec2f_make(10.5114622f, 78.8725586f);
    rc_vec2f end = rc_vec2f_make(92.1355972f, 64.2774353f);
    rc_ttf_edge long_curve = curve(start, rc_vec2f_make(56.2668724f, 66.7707214f), end);
    rc_ttf_edge edges[2] = {long_curve, line(end.x, end.y, start.x, start.y)};
    rc_image image = field(rc_view_ttf_edge_from_ptr(edges, RC_COUNT(edges)), rc_vec2i_make(100, 84), 3.0f, &fix->arena, fix->scratch);

    check_curve_field(image, long_curve, 3.0f);
}


// Halves round to even: with a spread of 255, a texel 2 inside is 128.5, and one 2 outside 126.5.
RC_TEST_STEP(sdf, halves_round_to_even, fix)
{
    rc_view_ttf_edge edges = rectangle(rc_vec2f_make(2.5f, 2.5f), rc_vec2f_make(19.5f, 19.5f), &fix->arena);
    rc_image image = field(edges, rc_vec2i_make(22, 22), 255.0f, &fix->arena, fix->scratch);

    RC_CHECK(byte_at(image, 4, 10), ==, 128u);
    RC_CHECK(byte_at(image, 0, 10), ==, 126u);
}


// A curve whose control point is on the line between its ends is that line.
RC_TEST_STEP(sdf, a_straight_curve_is_a_line, fix)
{
    rc_ttf_edge edges[4] = {
        curve(rc_vec2f_make(3.0f, 3.0f), rc_vec2f_make(9.0f, 3.0f), rc_vec2f_make(14.0f, 3.0f)),
        line(14.0f, 3.0f, 14.0f, 12.0f),
        line(14.0f, 12.0f, 3.0f, 12.0f),
        line(3.0f, 12.0f, 3.0f, 3.0f)
    };
    rc_view_ttf_edge rectangle_edges = rectangle(rc_vec2f_make(3.0f, 3.0f), rc_vec2f_make(14.0f, 12.0f), &fix->arena);
    rc_image curved = field(rc_view_ttf_edge_from_ptr(edges, RC_COUNT(edges)), rc_vec2i_make(17, 15), 3.0f, &fix->arena, fix->scratch);
    rc_image straight = field(rectangle_edges, rc_vec2i_make(17, 15), 3.0f, &fix->arena, fix->scratch);

    for (int32_t y = 0; y < curved.size.y; y++) {
        for (int32_t x = 0; x < curved.size.x; x++) {
            RC_CHECK(byte_at(curved, x, y), <=, byte_at(straight, x, y) + 1);
            RC_CHECK(byte_at(curved, x, y) + 1, >=, byte_at(straight, x, y));
        }
    }
}


// Beyond the spread, every texel saturates: none are inside with no edges at all, and a
// rectangle bigger than the image is deep inside in its middle.
RC_TEST_STEP(sdf, far_texels_saturate, fix)
{
    rc_image empty = field((rc_view_ttf_edge) {0}, rc_vec2i_make(9, 7), 2.0f, &fix->arena, fix->scratch);
    rc_view_ttf_edge big = rectangle(rc_vec2f_make(-50.0f, -50.0f), rc_vec2f_make(60.0f, 60.0f), &fix->arena);
    rc_image inside = field(big, rc_vec2i_make(9, 7), 2.0f, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(is_all(empty, 0));
    RC_CHECK_TRUE(is_all(inside, 255));
}


// A texel centre on an edge is at a distance of 0, which is the byte above the middle.
RC_TEST_STEP(sdf, a_centre_on_an_edge_is_at_the_middle, fix)
{
    rc_view_ttf_edge edges = rectangle(rc_vec2f_make(2.5f, 2.5f), rc_vec2f_make(8.5f, 6.5f), &fix->arena);
    rc_image image = field(edges, rc_vec2i_make(11, 9), 2.0f, &fix->arena, fix->scratch);

    RC_CHECK(byte_at(image, 2, 4), ==, 128u);
    RC_CHECK(byte_at(image, 5, 2), ==, 128u);
    RC_CHECK(byte_at(image, 8, 6), ==, 128u);
    RC_CHECK(byte_at(image, 1, 4), ==, encoded(-1.0f, 2.0f));
    RC_CHECK(byte_at(image, 3, 4), ==, encoded(1.0f, 2.0f));
}


// ---- inside and outside ----

// The winding rule doesn't care which way round a contour goes.
RC_TEST_STEP(sdf, either_way_round_is_the_same, fix)
{
    rc_array_ttf_edge clockwise = {0};
    rc_array_ttf_edge anticlockwise = {0};

    add_rectangle(&clockwise, rc_vec2f_make(2.25f, 3.5f), rc_vec2f_make(11.0f, 9.75f), false, &fix->arena);
    add_rectangle(&anticlockwise, rc_vec2f_make(2.25f, 3.5f), rc_vec2f_make(11.0f, 9.75f), true, &fix->arena);

    RC_CHECK_TRUE(is_same(field(clockwise.view, rc_vec2i_make(14, 13), 2.0f, &fix->arena, fix->scratch),
                          field(anticlockwise.view, rc_vec2i_make(14, 13), 2.0f, &fix->arena, fix->scratch)));
}


// A contour within another going the other way is a hole. Going the same way, its winding number
// is 2, which is still inside: the nonzero rule, not even-odd.
RC_TEST_STEP(sdf, the_winding_rule_is_nonzero, fix)
{
    rc_array_ttf_edge hole = {0};
    rc_array_ttf_edge twice = {0};

    add_rectangle(&hole, rc_vec2f_make(2.0f, 2.0f), rc_vec2f_make(18.0f, 18.0f), false, &fix->arena);
    add_rectangle(&hole, rc_vec2f_make(7.0f, 7.0f), rc_vec2f_make(13.0f, 13.0f), true, &fix->arena);
    add_rectangle(&twice, rc_vec2f_make(2.0f, 2.0f), rc_vec2f_make(18.0f, 18.0f), false, &fix->arena);
    add_rectangle(&twice, rc_vec2f_make(7.0f, 7.0f), rc_vec2f_make(13.0f, 13.0f), false, &fix->arena);

    RC_CHECK(byte_at(field(hole.view, rc_vec2i_make(20, 20), 4.0f, &fix->arena, fix->scratch), 10, 10), ==, encoded(-2.5f, 4.0f));
    RC_CHECK(byte_at(field(twice.view, rc_vec2i_make(20, 20), 4.0f, &fix->arena, fix->scratch), 10, 10), ==, encoded(2.5f, 4.0f));
    RC_CHECK(byte_at(field(hole.view, rc_vec2i_make(20, 20), 4.0f, &fix->arena, fix->scratch), 4, 10), ==, encoded(2.5f, 4.0f));
}


// Two circles of curves, one within the other: a hole if they go opposite ways, and inside if
// they go the same way.
RC_TEST_STEP(sdf, the_winding_rule_holds_for_curves, fix)
{
    rc_vec2f centre = rc_vec2f_make(12.0f, 12.0f);
    rc_view_ttf_edge outer = circle(centre, 9.0f, &fix->arena);
    rc_view_ttf_edge inner = circle(centre, 4.0f, &fix->arena);
    rc_array_ttf_edge hole = {0};
    rc_array_ttf_edge twice = {0};

    rc_array_ttf_edge_append(&hole, outer, &fix->arena);
    rc_array_ttf_edge_append(&hole, reversed(inner, &fix->arena), &fix->arena);
    rc_array_ttf_edge_append(&twice, outer, &fix->arena);
    rc_array_ttf_edge_append(&twice, inner, &fix->arena);

    RC_CHECK(byte_at(field(hole.view, rc_vec2i_make(24, 24), 3.0f, &fix->arena, fix->scratch), 12, 12), ==, 0u);
    RC_CHECK(byte_at(field(twice.view, rc_vec2i_make(24, 24), 3.0f, &fix->arena, fix->scratch), 12, 12), ==, 255u);
    RC_CHECK(byte_at(field(hole.view, rc_vec2i_make(24, 24), 3.0f, &fix->arena, fix->scratch), 5, 12), >=, 128u);
    RC_CHECK(byte_at(field(hole.view, rc_vec2i_make(24, 24), 3.0f, &fix->arena, fix->scratch), 1, 12), <, 128u);
}


// A diamond whose corners sit on rows of texel centres: a row through its side corners crosses it
// once each side, and the rows through its top and bottom corners only touch it, so are outside.
RC_TEST_STEP(sdf, corners_on_a_row_cross_it_once, fix)
{
    rc_ttf_edge edges[4] = {
        line(8.0f, 2.5f, 13.0f, 8.5f),
        line(13.0f, 8.5f, 8.0f, 14.5f),
        line(8.0f, 14.5f, 3.0f, 8.5f),
        line(3.0f, 8.5f, 8.0f, 2.5f)
    };
    rc_image image = field(rc_view_ttf_edge_from_ptr(edges, RC_COUNT(edges)), rc_vec2i_make(16, 17), 2.0f, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(is_row_outside(image, 2));
    RC_CHECK_TRUE(is_row_outside(image, 14));
    RC_CHECK(byte_at(image, 2, 8), <, 128u);
    RC_CHECK(byte_at(image, 3, 8), >=, 128u);
    RC_CHECK(byte_at(image, 12, 8), >=, 128u);
    RC_CHECK(byte_at(image, 13, 8), <, 128u);
}


// An arch of one curve, whose top, where it turns, is on a row of texel centres. The row only
// touches it there, so is outside, with no streak across it from counting one crossing.
RC_TEST_STEP(sdf, a_curve_turning_on_a_row_only_touches_it, fix)
{
    rc_ttf_edge edges[2] = {
        curve(rc_vec2f_make(2.0f, 13.0f), rc_vec2f_make(8.0f, 0.0f), rc_vec2f_make(14.0f, 13.0f)),
        line(14.0f, 13.0f, 2.0f, 13.0f)
    };
    rc_image image = field(rc_view_ttf_edge_from_ptr(edges, RC_COUNT(edges)), rc_vec2i_make(16, 16), 2.0f, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(is_row_outside(image, 6));
    RC_CHECK(byte_at(image, 7, 7), >=, 128u);
    RC_CHECK(byte_at(image, 8, 7), >=, 128u);
}


// The same, for an arch whose top rounds to 18.5, a row of texel centres, but where rounding loses
// both of the quadratic's roots for that row, so each side of the arch crosses it at its top. A
// search turned these numbers up.
RC_TEST_STEP(sdf, a_curve_turning_on_a_row_where_rounding_loses_it, fix)
{
    rc_vec2f start = rc_vec2f_make(4.0f, 26.9884415f);
    rc_vec2f end = rc_vec2f_make(28.0f, 28.0784435f);
    rc_ttf_edge edges[2] = {
        curve(start, rc_vec2f_make(16.0f, 9.48301506f), end),
        line(end.x, end.y, start.x, start.y)
    };
    rc_image image = field(rc_view_ttf_edge_from_ptr(edges, RC_COUNT(edges)), rc_vec2i_make(32, 32), 2.0f, &fix->arena, fix->scratch);

    RC_CHECK(byte_at(image, 5, 18), <, 128u);
    RC_CHECK(byte_at(image, 10, 18), <, 128u);
    RC_CHECK(byte_at(image, 21, 18), <, 128u);
    RC_CHECK(byte_at(image, 26, 18), <, 128u);
    RC_CHECK(byte_at(image, 15, 20), >=, 128u);
}


// ---- edges beyond the image ----

// The rectangle from min to max, and two more, wholly left of an image 16 wide and wholly right of
// it, going opposite ways.
static rc_view_ttf_edge beyond_the_image(rc_vec2f min, rc_vec2f max, rc_arena *arena)
{
    rc_array_ttf_edge edges = {0};

    add_rectangle(&edges, min, max, false, arena);
    add_rectangle(&edges, rc_vec2f_make(-20.0f, 2.0f), rc_vec2f_make(-10.0f, 10.0f), false, arena);
    add_rectangle(&edges, rc_vec2f_make(30.0f, 2.0f), rc_vec2f_make(40.0f, 10.0f), true, arena);
    return edges.view;
}


// A shape reaching past every side of the image still has its distances and winding within it,
// and contours wholly to the left or right of it cross its rows without being inside.
RC_TEST_STEP(sdf, edges_beyond_the_image_count, fix)
{
    rc_vec2f min = rc_vec2f_make(-6.0f, -4.0f);
    rc_vec2f max = rc_vec2f_make(9.0f, 30.0f);
    float spread = 3.0f;
    rc_image image = field(beyond_the_image(min, max, &fix->arena), rc_vec2i_make(16, 12), spread, &fix->arena, fix->scratch);

    check_rectangle_field(image, min, max, spread);
}


// Images one texel wide or high.
RC_TEST_STEP(sdf, thin_images_have_their_distances, fix)
{
    rc_vec2f min = rc_vec2f_make(0.25f, 1.5f);
    rc_vec2f max = rc_vec2f_make(4.0f, 3.5f);
    rc_view_ttf_edge edges = rectangle(min, max, &fix->arena);

    check_rectangle_field(field(edges, rc_vec2i_make(1, 6), 2.0f, &fix->arena, fix->scratch), min, max, 2.0f);
    check_rectangle_field(field(edges, rc_vec2i_make(6, 1), 2.0f, &fix->arena, fix->scratch), min, max, 2.0f);
}


// A sub-image of a bigger image gets the same field as an image of its own, and its neighbours are
// left alone.
RC_TEST_STEP(sdf, a_subimage_gets_only_its_own_texels, fix)
{
    rc_view_ttf_edge edges = circle(rc_vec2f_make(6.0f, 5.0f), 4.0f, &fix->arena);
    rc_image atlas = rc_image_make(rc_vec2i_make(20, 16), RC_PIXEL_FORMAT_R8, &fix->arena);
    rc_box2i region = rc_box2i_make_pos_size(rc_vec2i_make(7, 3), rc_vec2i_make(12, 10));
    rc_image own = field(edges, rc_box2i_size(region), 2.0f, &fix->arena, fix->scratch);

    rc_image_fill(atlas, 0x5a);
    rc_sdf_rasterise(rc_image_subimage(atlas, region), edges, 2.0f, fix->scratch);

    RC_CHECK_TRUE(is_same(rc_image_subimage(atlas, region), own));
    RC_CHECK_TRUE(is_all(rc_image_subimage(atlas, rc_box2i_make(rc_vec2i_make(0, 0), rc_vec2i_make(7, 16))), 0x5a));
    RC_CHECK_TRUE(is_all(rc_image_subimage(atlas, rc_box2i_make(rc_vec2i_make(19, 0), rc_vec2i_make(20, 16))), 0x5a));
    RC_CHECK_TRUE(is_all(rc_image_subimage(atlas, rc_box2i_make(rc_vec2i_make(7, 0), rc_vec2i_make(19, 3))), 0x5a));
    RC_CHECK_TRUE(is_all(rc_image_subimage(atlas, rc_box2i_make(rc_vec2i_make(7, 13), rc_vec2i_make(19, 16))), 0x5a));
}


// An image with no texels has nothing written to it, and no trouble.
RC_TEST_STEP(sdf, an_empty_image_is_fine, fix)
{
    rc_view_ttf_edge edges = rectangle(rc_vec2f_make(1.0f, 1.0f), rc_vec2f_make(5.0f, 5.0f), &fix->arena);

    RC_CHECK(field(edges, rc_vec2i_make(0, 6), 2.0f, &fix->arena, fix->scratch).pixels.num, ==, 0u);
    RC_CHECK(field(edges, rc_vec2i_make(6, 0), 2.0f, &fix->arena, fix->scratch).pixels.num, ==, 0u);
}


// True if image is the field of a point at (4, 4) with a spread of 4: outside, at the distance
// from it, everywhere.
static bool is_point_field(rc_image image)
{
    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            float distance = rc_vec2f_length(rc_vec2f_sub(centre_of(x, y), rc_vec2f_make(4.0f, 4.0f)));

            if (byte_at(image, x, y) != encoded(-distance, 4.0f)) {
                return false;
            }
        }
    }

    return true;
}


// A line of no length, and a curve whose points coincide, are points: a texel's distance is to
// them, and they cross no rows.
RC_TEST_STEP(sdf, points_are_points, fix)
{
    rc_vec2f point = rc_vec2f_make(4.0f, 4.0f);
    rc_ttf_edge line_point = line(point.x, point.y, point.x, point.y);
    rc_ttf_edge curve_point = curve(point, point, point);

    RC_CHECK_TRUE(is_point_field(field(rc_view_ttf_edge_from_ptr(&line_point, 1), rc_vec2i_make(9, 8), 4.0f, &fix->arena, fix->scratch)));
    RC_CHECK_TRUE(is_point_field(field(rc_view_ttf_edge_from_ptr(&curve_point, 1), rc_vec2i_make(9, 8), 4.0f, &fix->arena, fix->scratch)));
}


// ---- Roboto ----

// Some of Roboto's glyphs at 32 pixels per em, laid out as the font code will lay them: scaled
// with y down, moved by whole texels to leave the spread around their bounds. Their fields were
// checked against a brute force in double precision, where every texel was within one of it, and
// against FreeType's SDF renderer, where the mean difference was a fiftieth of a texel. The hash
// keeps them, on every target.
RC_TEST_STEP(sdf, roboto_glyphs, fix)
{
    static const uint32_t codepoints[] = {'a', 'g', 'R', 'S', '8', '&', '@', '%', 0x20ac};
    rc_ttf_result parsed = rc_ttf_parse(load_roboto(&fix->arena));
    float scale = 32.0f / 2048.0f;
    float spread = 4.0f;
    uint32_t hash = 0;

    RC_CHECK(parsed.error, ==, (uint8_t)RC_TTF_ERROR_NONE);

    for (uint32_t i = 0; i < RC_COUNT(codepoints); i++) {
        uint32_t glyph = rc_ttf_glyph(&parsed.ttf, codepoints[i]);

        hash = rc_hash_combine(hash, hash_image(glyph_field(&parsed.ttf, glyph, scale, spread, &fix->arena, fix->scratch)));
    }

    RC_CHECK(hash, ==, 1360619911u);
}

