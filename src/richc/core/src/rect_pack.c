// rect_pack.c
//
// MaxRects with best short side fit. A placed rectangle, grown by the spacing on every side, is cut
// out of each free rectangle it overlaps: that free rectangle is removed, and its parts left of,
// right of, above and below the grown one are added, unless a free rectangle already holds them.
//
// That check keeps the list free of any rectangle inside another. The parts of one parent never
// lie inside one another: left and right span its whole height and above and below its whole
// width, which the others don't, and each pair is apart. A part inside a later part from another
// parent would lie inside that parent, which is still in the list when the earlier part is
// checked, so it is caught then. No older rectangle can lie inside a part, since it would lie
// inside the part's parent too.

#include "richc/rect_pack.h"

#include "richc/array/u32.h"
#include "richc/math/array/box2i.h"

enum {
    RC_RECT_PACK_FREE_CAPACITY = 64   // the free list's room to begin with
};


// ---- order ----

// True if the rectangle at a should go in before the one at b: the longer its longer side, then
// the earlier it comes.
static bool rc_rect_pack_goes_before(const rc_view_vec2i *sizes, uint32_t a, uint32_t b)
{
    rc_vec2i size_a = rc_view_vec2i_get(*sizes, a);
    rc_vec2i size_b = rc_view_vec2i_get(*sizes, b);
    int32_t longer_a = rc_max_i32(size_a.x, size_a.y);
    int32_t longer_b = rc_max_i32(size_b.x, size_b.y);

    if (longer_a != longer_b) {
        return longer_a > longer_b;
    }

    return a < b;
}


// Sort indices of sizes into the order they go in.
#define RC_SORT_TYPE uint32_t
#define RC_SORT_NAME rc_rect_pack_sort
#define RC_SORT_SPAN rc_span_u32
#define RC_SORT_CTX const rc_view_vec2i
#define RC_SORT_CMP(sizes, a, b) rc_rect_pack_goes_before(sizes, a, b)
#include "richc/algorithm/sort.template.h"


// The indices of sizes, in the order they go in.
static rc_span_u32 rc_rect_pack_order(rc_view_vec2i sizes, rc_arena *scratch)
{
    rc_span_u32 order = rc_span_u32_make(sizes.num, scratch);

    for (uint32_t i = 0; i < order.num; i++) {
        rc_span_u32_set(order, i, i);
    }

    rc_rect_pack_sort(order, &sizes);
    return order;
}


// ---- the free list ----

// The free rectangle that size fits best, the first of any that fit equally well, or RC_INDEX_NONE
// if it fits none. The best leaves the least on whichever axis it leaves less.
static uint32_t rc_rect_pack_best_fit(rc_view_box2i free_list, rc_vec2i size)
{
    uint32_t best = RC_INDEX_NONE;
    int32_t best_gap = INT32_MAX;

    for (uint32_t i = 0; i < free_list.num; i++) {
        rc_vec2i gaps = rc_vec2i_sub(rc_box2i_size(rc_view_box2i_get(free_list, i)), size);
        int32_t gap = rc_min_i32(gaps.x, gaps.y);

        if (gap < 0 || gap >= best_gap) {
            continue;
        }

        best = i;
        best_gap = gap;
    }

    return best;
}


// True if a free rectangle holds box.
static bool rc_rect_pack_is_held(rc_view_box2i free_list, rc_box2i box)
{
    for (uint32_t i = 0; i < free_list.num; i++) {
        if (rc_box2i_contains(rc_view_box2i_get(free_list, i), box)) {
            return true;
        }
    }

    return false;
}


// Add part to the free list, unless a free rectangle holds it.
static void rc_rect_pack_push_unless_held(rc_array_box2i *free_list, rc_box2i part, rc_arena *scratch)
{
    if (rc_rect_pack_is_held(free_list->view, part)) {
        return;
    }

    rc_array_box2i_push(free_list, part, scratch);
}


// Add the free rectangle from min to max, unless it is empty or a free rectangle holds it. A part
// whose cut reaches past its parent's edge has min past max, so it is tested before the box is
// made, which would put the corners back in order.
static void rc_rect_pack_push_part(rc_array_box2i *free_list, rc_vec2i min, rc_vec2i max, rc_arena *scratch)
{
    if (min.x >= max.x || min.y >= max.y) {
        return;
    }

    rc_rect_pack_push_unless_held(free_list, rc_box2i_make(min, max), scratch);
}


// Take the free rectangle at index out of the list, and return it. The last moves into its place.
static rc_box2i rc_rect_pack_remove(rc_array_box2i *free_list, uint32_t index)
{
    rc_box2i removed = rc_array_box2i_get(free_list, index);
    rc_box2i last = rc_array_box2i_pop(free_list);

    if (index < free_list->num) {
        rc_array_box2i_set(free_list, index, last);
    }

    return removed;
}


// Replace the free rectangle at index with its parts left of, right of, above and below cut. It
// leaves the list first, or it would hold every one of its parts.
static void rc_rect_pack_cut(rc_array_box2i *free_list, uint32_t index, rc_box2i cut, rc_arena *scratch)
{
    rc_box2i box = rc_rect_pack_remove(free_list, index);
    rc_vec2i min = rc_box2i_min(box);
    rc_vec2i max = rc_box2i_max(box);
    rc_vec2i cut_min = rc_box2i_min(cut);
    rc_vec2i cut_max = rc_box2i_max(cut);

    rc_rect_pack_push_part(free_list, min, rc_vec2i_make(cut_min.x, max.y), scratch);
    rc_rect_pack_push_part(free_list, rc_vec2i_make(cut_max.x, min.y), max, scratch);
    rc_rect_pack_push_part(free_list, min, rc_vec2i_make(max.x, cut_min.y), scratch);
    rc_rect_pack_push_part(free_list, rc_vec2i_make(min.x, cut_max.y), max, scratch);
}


// Cut placed, grown by the spacing, out of every free rectangle it overlaps. The parts never
// overlap it, so the scan passes over them as it reaches them.
static void rc_rect_pack_take(rc_array_box2i *free_list, rc_box2i placed, int32_t spacing, rc_arena *scratch)
{
    rc_box2i cut = rc_box2i_make_with_margin(rc_box2i_min(placed), rc_box2i_max(placed), spacing);
    uint32_t i = 0;

    while (i < free_list->num) {
        if (rc_box2i_intersects(rc_array_box2i_get(free_list, i), cut)) {
            rc_rect_pack_cut(free_list, i, cut, scratch);
            continue;
        }

        i++;
    }
}


// ---- packing ----

// Take size out of the free rectangle at index, at its corner, returning the corner.
static rc_vec2i rc_rect_pack_take_at(rc_array_box2i *free_list, uint32_t index, rc_vec2i size, int32_t spacing, rc_arena *scratch)
{
    rc_vec2i corner = rc_box2i_min(rc_array_box2i_get(free_list, index));

    rc_rect_pack_take(free_list, rc_box2i_make_pos_size(corner, size), spacing, scratch);
    return corner;
}


// Place the rectangle at index in the free rectangle it fits best, recording where it went.
// False if it fits none.
static bool rc_rect_pack_place(rc_array_box2i *free_list, rc_span_vec2i positions, uint32_t index, rc_vec2i size, int32_t spacing,
                               rc_arena *scratch)
{
    uint32_t best = rc_rect_pack_best_fit(free_list->view, size);

    if (best == RC_INDEX_NONE) {
        return false;
    }

    rc_span_vec2i_set(positions, index, rc_rect_pack_take_at(free_list, best, size, spacing, scratch));
    return true;
}


// True if a side or the spacing is from 0 to RC_RECT_PACK_MAX_SIZE.
static bool rc_rect_pack_is_in_range(int32_t value)
{
    return value >= 0 && value <= RC_RECT_PACK_MAX_SIZE;
}


// True if both of size's sides are in range.
static bool rc_rect_pack_is_size_in_range(rc_vec2i size)
{
    return rc_rect_pack_is_in_range(size.x) && rc_rect_pack_is_in_range(size.y);
}


// True if every side of sizes is in range.
static bool rc_rect_pack_are_sizes_in_range(rc_view_vec2i sizes)
{
    for (uint32_t i = 0; i < sizes.num; i++) {
        if (!rc_rect_pack_is_size_in_range(rc_view_vec2i_get(sizes, i))) {
            return false;
        }
    }

    return true;
}


// True if size has no width or no height, so it takes no room.
static bool rc_rect_pack_takes_no_room(rc_vec2i size)
{
    return size.x == 0 || size.y == 0;
}


// Pack sizes into container, once the arguments are checked.
static rc_rect_pack_result rc_rect_pack_into(rc_view_vec2i sizes, rc_vec2i container, int32_t spacing, rc_arena *arena, rc_arena *scratch)
{
    rc_arena_mark mark = rc_arena_save(arena);
    rc_span_vec2i positions = rc_span_vec2i_make(sizes.num, arena);
    rc_span_u32 order = rc_rect_pack_order(sizes, scratch);
    rc_array_box2i free_list = rc_array_box2i_make(RC_RECT_PACK_FREE_CAPACITY, scratch);

    rc_rect_pack_push_part(&free_list, rc_vec2i_make_zero(), container, scratch);
    for (uint32_t i = 0; i < order.num; i++) {
        uint32_t index = rc_span_u32_get(order, i);
        rc_vec2i size = rc_view_vec2i_get(sizes, index);

        if (rc_rect_pack_takes_no_room(size)) {
            rc_span_vec2i_set(positions, index, rc_vec2i_make_zero());
            continue;
        }

        if (!rc_rect_pack_place(&free_list, positions, index, size, spacing, scratch)) {
            rc_arena_restore(arena, mark);
            return (rc_rect_pack_result) {0};
        }
    }

    return (rc_rect_pack_result) {.positions = positions.view, .packed = true};
}


rc_rect_pack_result rc_rect_pack(rc_view_vec2i sizes, rc_vec2i container, int32_t spacing, rc_arena *arena, rc_arena scratch)
{
    RC_ASSERT(!rc_arena_is_same(arena, &scratch));
    RC_ASSERT(rc_rect_pack_is_size_in_range(container));
    RC_ASSERT(rc_rect_pack_is_in_range(spacing));
    RC_ASSERT(rc_rect_pack_are_sizes_in_range(sizes));

    return rc_rect_pack_into(sizes, container, spacing, arena, &scratch);
}
