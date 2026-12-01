// font/sdf.c
//
// Each edge is visited once, and leaves two things in scratch for every texel: the squared distance
// to the nearest edge so far, and the winding number's changes. Once every edge has been visited,
// each row is written from right to left, its winding number summed along the way.
//
// The distance is only worked out for texels within the spread of an edge's bounds, as further ones
// saturate. A line's nearest point comes from projecting onto it, and a curve's where the distance
// stops changing along it, at the roots of a cubic, or at its ends. On a long curve, the cubic's
// coefficients lose enough to cancellation to put its roots a little out, so each takes a step of
// Newton's method on the curve itself.
//
// The winding number counts the edges crossing a ray from a texel's centre to the right. An edge
// crosses the row through a centre if it starts at or above it and ends below, or the other way
// round, so where two edges meet on the row exactly one of them crosses it, or neither or both
// when the row only touches the outline there. Each crossing is recorded at the last texel whose
// centre is left of it, so a sum from the right of the row counts it for every texel up to there. A
// curve is first cut at its turning point in y, if it has one, into pieces that each cross a row
// at most once.

#include "sdf.h"

#include <float.h>

#include "richc/array/f32.h"
#include "richc/array/i32.h"
#include "richc/math/solve.h"

// Half of 255: the bytes for a spread of distance, and the byte for none, midway between the ends.
#define RC_SDF_HALF_RANGE 127.5f

// The squared distances and winding changes for every texel of an image, row after row.
typedef struct rc_sdf_field {
    rc_span_f32 nearest;      // squared distance to the nearest edge so far, at most the spread's
    rc_span_i32 crossings;    // directions of edges crossing from its centre to the next, or beyond
    rc_vec2i size;
} rc_sdf_field;

// A curve as start + 2 t pull + t^2 bend, for t from 0 to 1, with the coefficients of its distance
// cubic that don't depend on the texel. The distance from p changes with t as the dot product of
// pull + t bend with the offset from p, start - p + 2 t pull + t^2 bend, so it stops changing
// where bend.bend t^3 + 3 pull.bend t^2 + (2 pull.pull + offset.bend) t + offset.pull is 0.
typedef struct rc_sdf_curve {
    rc_vec2f start;
    rc_vec2f pull;            // control - start
    rc_vec2f bend;            // start - 2 control + end
    rc_vec2f end;
    rc_box2f bounds;          // of all three points, which the curve stays within
    float cubic_t3;           // bend.bend
    float cubic_t2;           // 3 pull.bend
    float cubic_t1;           // 2 pull.pull, before offset.bend is added
} rc_sdf_curve;

// Part of a curve that only goes up or only goes down, from t0 to t1, where it is at y0 and y1.
typedef struct rc_sdf_piece {
    float t0;
    float t1;
    float y0;
    float y1;
} rc_sdf_piece;


// ---- texels ----

// How many texels of a row or column of count have their centres before position. rc_max_f32 gives
// its second argument for a NaN, so even one comes to 0.
static int32_t rc_sdf_centres_before(float position, int32_t count)
{
    float centres = rc_ceil_f32(position - 0.5f);

    return (int32_t)rc_min_f32(rc_max_f32(centres, 0.0f), (float)count);
}


// The texels of size whose centres are within box.
static rc_box2i rc_sdf_texels_within(rc_vec2i size, rc_box2f box)
{
    rc_vec2f min = rc_box2f_min(box);
    rc_vec2f max = rc_box2f_max(box);
    rc_vec2i first = rc_vec2i_make(rc_sdf_centres_before(min.x, size.x), rc_sdf_centres_before(min.y, size.y));
    rc_vec2i end = rc_vec2i_make(rc_sdf_centres_before(max.x, size.x), rc_sdf_centres_before(max.y, size.y));

    return rc_box2i_make(first, end);
}


// The centre of texel (x, y).
static rc_vec2f rc_sdf_centre(int32_t x, int32_t y)
{
    return rc_vec2f_make((float)x + 0.5f, (float)y + 0.5f);
}


// Where texel (x, y) is in field's spans.
static uint32_t rc_sdf_index(rc_sdf_field field, int32_t x, int32_t y)
{
    return (uint32_t)y * (uint32_t)field.size.x + (uint32_t)x;
}


// Keep distance_sqr at texel (x, y) if it is the nearest yet.
static void rc_sdf_lower(rc_sdf_field field, int32_t x, int32_t y, float distance_sqr)
{
    uint32_t index = rc_sdf_index(field, x, y);
    float nearest = rc_span_f32_get(field.nearest, index);

    rc_span_f32_set(field.nearest, index, rc_min_f32(nearest, distance_sqr));
}


// Add direction to the crossings at index.
static void rc_sdf_add_crossing(rc_sdf_field field, uint32_t index, int32_t direction)
{
    rc_span_i32_set(field.crossings, index, rc_span_i32_get(field.crossings, index) + direction);
}


// Record an edge crossing row y at x, going down if direction is 1 or up if -1. A crossing left of
// every centre in the row is inside none of them.
static void rc_sdf_cross(rc_sdf_field field, int32_t y, float x, int32_t direction)
{
    int32_t texels_left = rc_sdf_centres_before(x, field.size.x);

    if (texels_left == 0) {
        return;
    }

    rc_sdf_add_crossing(field, rc_sdf_index(field, texels_left - 1, y), direction);
}


// ---- lines ----

// The squared distance from p to the line from start to start + along, whose squared length is
// length_sqr, which the caller works out once for all its texels.
static float rc_sdf_line_distance_sqr(rc_vec2f start, rc_vec2f along, float length_sqr, rc_vec2f p)
{
    float projected = length_sqr > 0.0f ? rc_vec2f_dot(rc_vec2f_sub(p, start), along) / length_sqr : 0.0f;
    float t = rc_min_f32(rc_max_f32(projected, 0.0f), 1.0f);

    return rc_vec2f_lengthsqr(rc_vec2f_sub(rc_vec2f_add(start, rc_vec2f_scalar_mul(along, t)), p));
}


// Lower the distances within spread of the line from start to end.
static void rc_sdf_line_distances(rc_sdf_field field, rc_vec2f start, rc_vec2f end, float spread)
{
    rc_box2i texels = rc_sdf_texels_within(field.size, rc_box2f_make_with_margin(start, end, spread));
    rc_vec2i first = rc_box2i_min(texels);
    rc_vec2i last = rc_box2i_max(texels);
    rc_vec2f along = rc_vec2f_sub(end, start);
    float length_sqr = rc_vec2f_lengthsqr(along);

    for (int32_t y = first.y; y < last.y; y++) {
        for (int32_t x = first.x; x < last.x; x++) {
            rc_sdf_lower(field, x, y, rc_sdf_line_distance_sqr(start, along, length_sqr, rc_sdf_centre(x, y)));
        }
    }
}


// Where the line from start to end crosses y, which it spans.
static float rc_sdf_line_x(rc_vec2f start, rc_vec2f end, float y)
{
    return start.x + (y - start.y) * (end.x - start.x) / (end.y - start.y);
}


// Record where the line from start to end crosses each row.
static void rc_sdf_line_crossings(rc_sdf_field field, rc_vec2f start, rc_vec2f end)
{
    int32_t direction = end.y > start.y ? 1 : -1;
    int32_t first = rc_sdf_centres_before(rc_min_f32(start.y, end.y), field.size.y);
    int32_t last = rc_sdf_centres_before(rc_max_f32(start.y, end.y), field.size.y);

    for (int32_t y = first; y < last; y++) {
        float centre_y = (float)y + 0.5f;

        rc_sdf_cross(field, y, rc_sdf_line_x(start, end, centre_y), direction);
    }
}


// ---- curves ----

// edge, a curve, with what its distances need worked out once.
static rc_sdf_curve rc_sdf_curve_make(rc_ttf_edge edge)
{
    rc_vec2f pull = rc_vec2f_sub(edge.control, edge.start);
    rc_vec2f bend = rc_vec2f_add(rc_vec2f_sub(edge.start, rc_vec2f_scalar_mul(edge.control, 2.0f)), edge.end);

    return (rc_sdf_curve) {
        .start = edge.start,
        .pull = pull,
        .bend = bend,
        .end = edge.end,
        .bounds = rc_box2f_expand(rc_box2f_make(edge.start, edge.end), edge.control),
        .cubic_t3 = rc_vec2f_dot(bend, bend),
        .cubic_t2 = 3.0f * rc_vec2f_dot(pull, bend),
        .cubic_t1 = 2.0f * rc_vec2f_dot(pull, pull)
    };
}


// The point of curve at t.
static rc_vec2f rc_sdf_curve_at(rc_sdf_curve curve, float t)
{
    return rc_vec2f_add3(curve.start, rc_vec2f_scalar_mul(curve.pull, 2.0f * t), rc_vec2f_scalar_mul(curve.bend, t * t));
}


// The squared distance from p to the point of curve at t, kept within the curve.
static float rc_sdf_curve_distance_sqr_at(rc_sdf_curve curve, rc_vec2f p, float t)
{
    float within = rc_min_f32(rc_max_f32(t, 0.0f), 1.0f);

    return rc_vec2f_lengthsqr(rc_vec2f_sub(rc_sdf_curve_at(curve, within), p));
}


// t moved by a Newton step towards where the distance from p to curve stops changing: where the
// offset from p is square to the curve's direction, pull + t bend. Their dot product changes with t
// as 2 direction.direction + offset.bend, and where that isn't positive the distance is nearer a
// greatest than a least, so t stays.
static float rc_sdf_newton_step(rc_sdf_curve curve, rc_vec2f p, float t)
{
    rc_vec2f offset = rc_vec2f_sub(rc_sdf_curve_at(curve, t), p);
    rc_vec2f direction = rc_vec2f_add(curve.pull, rc_vec2f_scalar_mul(curve.bend, t));
    float slope = 2.0f * rc_vec2f_lengthsqr(direction) + rc_vec2f_dot(offset, curve.bend);

    return slope > 0.0f ? t - rc_vec2f_dot(offset, direction) / slope : t;
}


// The squared distance from p to curve near root, a root of its distance cubic, after a Newton step
// from it.
static float rc_sdf_root_distance_sqr(rc_sdf_curve curve, rc_vec2f p, float root)
{
    return rc_sdf_curve_distance_sqr_at(curve, p, rc_sdf_newton_step(curve, p, root));
}


// The squared distance from p to curve: the least at its ends, and near where its distance cubic
// is 0.
static float rc_sdf_curve_distance_sqr(rc_sdf_curve curve, rc_vec2f p)
{
    rc_vec2f offset = rc_vec2f_sub(curve.start, p);
    float cubic_t1 = curve.cubic_t1 + rc_vec2f_dot(offset, curve.bend);
    float cubic_t0 = rc_vec2f_dot(offset, curve.pull);
    rc_cubic_roots roots = rc_solve_cubic(curve.cubic_t3, curve.cubic_t2, cubic_t1, cubic_t0);
    float nearest = rc_min_f32(rc_vec2f_lengthsqr(offset), rc_vec2f_lengthsqr(rc_vec2f_sub(curve.end, p)));

    for (uint32_t i = 0; i < roots.num_roots; i++) {
        nearest = rc_min_f32(nearest, rc_sdf_root_distance_sqr(curve, p, roots.root[i]));
    }

    return nearest;
}


// The squared distance from p to the nearest point of box, or 0 inside it.
static float rc_sdf_box_distance_sqr(rc_box2f box, rc_vec2f p)
{
    rc_vec2f below = rc_vec2f_sub(rc_box2f_min(box), p);
    rc_vec2f above = rc_vec2f_sub(p, rc_box2f_max(box));
    rc_vec2f outside = rc_vec2f_component_max(rc_vec2f_component_max(below, above), rc_vec2f_make_zero());

    return rc_vec2f_lengthsqr(outside);
}


// Lower the distance at texel (x, y) to curve, unless the curve's bounds are already further.
static void rc_sdf_curve_lower(rc_sdf_field field, rc_sdf_curve curve, int32_t x, int32_t y)
{
    rc_vec2f centre = rc_sdf_centre(x, y);
    float nearest = rc_span_f32_get(field.nearest, rc_sdf_index(field, x, y));

    if (rc_sdf_box_distance_sqr(curve.bounds, centre) >= nearest) {
        return;
    }

    rc_sdf_lower(field, x, y, rc_sdf_curve_distance_sqr(curve, centre));
}


// Lower the distances within spread of curve.
static void rc_sdf_curve_distances(rc_sdf_field field, rc_sdf_curve curve, float spread)
{
    rc_box2f reach = rc_box2f_make_with_margin(rc_box2f_min(curve.bounds), rc_box2f_max(curve.bounds), spread);
    rc_box2i texels = rc_sdf_texels_within(field.size, reach);
    rc_vec2i first = rc_box2i_min(texels);
    rc_vec2i last = rc_box2i_max(texels);

    for (int32_t y = first.y; y < last.y; y++) {
        for (int32_t x = first.x; x < last.x; x++) {
            rc_sdf_curve_lower(field, curve, x, y);
        }
    }
}


// How far t is outside piece, or 0 within it.
static float rc_sdf_outside(rc_sdf_piece piece, float t)
{
    return rc_max_f32(rc_max_f32(piece.t0 - t, t - piece.t1), 0.0f);
}


// The end of piece nearer y.
static float rc_sdf_nearer_end(rc_sdf_piece piece, float y)
{
    return rc_abs_f32(piece.y0 - y) <= rc_abs_f32(piece.y1 - y) ? piece.t0 : piece.t1;
}


// Where piece of curve crosses y, which it spans: the root nearest the piece, kept within it in
// case rounding put it just outside. Rounding can also lose both roots where the piece only just
// reaches y at its turning point, and then the end nearer y is near enough.
static float rc_sdf_piece_t(rc_sdf_curve curve, rc_sdf_piece piece, float y)
{
    rc_quadratic_roots roots = rc_solve_quadratic(curve.bend.y, 2.0f * curve.pull.y, curve.start.y - y);
    float t = rc_sdf_nearer_end(piece, y);
    float outside = FLT_MAX;

    for (uint32_t i = 0; i < roots.num_roots; i++) {
        float root_outside = rc_sdf_outside(piece, roots.root[i]);

        if (root_outside < outside) {
            t = roots.root[i];
            outside = root_outside;
        }
    }

    return rc_min_f32(rc_max_f32(t, piece.t0), piece.t1);
}


// Record where piece of curve crosses each row.
static void rc_sdf_piece_crossings(rc_sdf_field field, rc_sdf_curve curve, rc_sdf_piece piece)
{
    int32_t direction = piece.y1 > piece.y0 ? 1 : -1;
    int32_t first = rc_sdf_centres_before(rc_min_f32(piece.y0, piece.y1), field.size.y);
    int32_t last = rc_sdf_centres_before(rc_max_f32(piece.y0, piece.y1), field.size.y);

    for (int32_t y = first; y < last; y++) {
        float centre_y = (float)y + 0.5f;
        float t = rc_sdf_piece_t(curve, piece, centre_y);

        rc_sdf_cross(field, y, rc_sdf_curve_at(curve, t).x, direction);
    }
}


// Where curve turns in y, or 0 if it doesn't between its ends.
static float rc_sdf_turning_point(rc_sdf_curve curve)
{
    float t = curve.bend.y != 0.0f ? -curve.pull.y / curve.bend.y : 0.0f;

    return t > 0.0f && t < 1.0f ? t : 0.0f;
}


// Record where curve crosses each row either side of turn, where it turns in y. Both pieces take
// its y from one sum, so a row through it is crossed twice or not at all.
static void rc_sdf_turning_crossings(rc_sdf_field field, rc_sdf_curve curve, float turn)
{
    float turn_y = rc_sdf_curve_at(curve, turn).y;

    rc_sdf_piece_crossings(field, curve, (rc_sdf_piece) {.t0 = 0.0f, .t1 = turn, .y0 = curve.start.y, .y1 = turn_y});
    rc_sdf_piece_crossings(field, curve, (rc_sdf_piece) {.t0 = turn, .t1 = 1.0f, .y0 = turn_y, .y1 = curve.end.y});
}


// Record where curve crosses each row, in one piece, or two if it turns in y.
static void rc_sdf_curve_crossings(rc_sdf_field field, rc_sdf_curve curve)
{
    float turn = rc_sdf_turning_point(curve);

    if (turn == 0.0f) {
        rc_sdf_piece_crossings(field, curve, (rc_sdf_piece) {.t0 = 0.0f, .t1 = 1.0f, .y0 = curve.start.y, .y1 = curve.end.y});
        return;
    }

    rc_sdf_turning_crossings(field, curve, turn);
}


// ---- the field ----

// A field of size with no crossings, and every distance as far as the spread.
static rc_sdf_field rc_sdf_field_make(rc_vec2i size, float spread, rc_arena *scratch)
{
    uint32_t count = (uint32_t)size.x * (uint32_t)size.y;
    rc_span_f32 nearest = rc_span_f32_make(count, scratch);

    for (uint32_t i = 0; i < count; i++) {
        rc_span_f32_set(nearest, i, spread * spread);
    }

    return (rc_sdf_field) {
        .nearest = nearest,
        .crossings = rc_span_i32_make_zero(count, scratch),
        .size = size
    };
}


// Add curve's distances and crossings to field.
static void rc_sdf_add_curve(rc_sdf_field field, rc_sdf_curve curve, float spread)
{
    rc_sdf_curve_distances(field, curve, spread);
    rc_sdf_curve_crossings(field, curve);
}


// Add edge's distances and crossings to field.
static void rc_sdf_add_edge(rc_sdf_field field, rc_ttf_edge edge, float spread)
{
    if (edge.curved) {
        rc_sdf_add_curve(field, rc_sdf_curve_make(edge), spread);
        return;
    }

    rc_sdf_line_distances(field, edge.start, edge.end, spread);
    rc_sdf_line_crossings(field, edge.start, edge.end);
}


// The byte for a signed distance. A NaN comes to 0, as in rc_sdf_centres_before.
static uint8_t rc_sdf_encode(float distance, float spread)
{
    float value = RC_SDF_HALF_RANGE + RC_SDF_HALF_RANGE * distance / spread;

    return (uint8_t)rc_round_even_f32(rc_min_f32(rc_max_f32(value, 0.0f), 255.0f));
}


// Write row y of field into image, summing the winding number from the right.
static void rc_sdf_write_row(rc_image image, rc_sdf_field field, int32_t y, float spread)
{
    rc_span_bytes row = rc_image_row(image, y);
    int32_t winding = 0;

    for (int32_t x = field.size.x - 1; x >= 0; x--) {
        uint32_t index = rc_sdf_index(field, x, y);
        float distance = rc_sqrt_f32(rc_span_f32_get(field.nearest, index));

        winding += rc_span_i32_get(field.crossings, index);
        rc_span_bytes_set(row, (uint32_t)x, rc_sdf_encode(winding != 0 ? distance : -distance, spread));
    }
}


// Write field into image, row by row.
static void rc_sdf_write(rc_image image, rc_sdf_field field, float spread)
{
    for (int32_t y = 0; y < image.size.y; y++) {
        rc_sdf_write_row(image, field, y, spread);
    }
}


// The field of edges over an image of size.
static rc_sdf_field rc_sdf_field_of_edges(rc_view_ttf_edge edges, rc_vec2i size, float spread, rc_arena *scratch)
{
    rc_sdf_field field = rc_sdf_field_make(size, spread, scratch);

    for (uint32_t i = 0; i < edges.num; i++) {
        rc_sdf_add_edge(field, rc_view_ttf_edge_get(edges, i), spread);
    }

    return field;
}


void rc_sdf_rasterise(rc_image image, rc_view_ttf_edge edges, float spread, rc_arena scratch)
{
    RC_ASSERT(rc_image_format(image) == RC_PIXEL_FORMAT_R8);
    RC_ASSERT(image.size.x <= RC_SDF_MAX_SIZE && image.size.y <= RC_SDF_MAX_SIZE);
    RC_ASSERT(spread > 0.0f);

    rc_sdf_write(image, rc_sdf_field_of_edges(edges, image.size, spread, &scratch), spread);
}
