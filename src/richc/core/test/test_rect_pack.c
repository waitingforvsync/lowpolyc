// test_rect_pack.c
//
// Tests for rc_rect_pack: where rectangles go, the gap between them, what doesn't fit, and many
// sets checked for overlaps.
//
// The exact positions expected come from the old richc's packer, which runs the same algorithm.
// Its order among sizes with the same longest side was whatever its sort left, so those sets have
// no two longest sides the same.

#include "richc/rect_pack.h"

#include "richc/math/box2i.h"
#include "richc/mem.h"
#include "richc/random.h"
#include "richc/test.h"

enum {
    DIRTY_BYTES = 4096   // the bytes of the arena dirtied before each test
};

// Each test packs into one arena, with another for scratch. The arena starts dirty, so a position
// left unwritten shows.
RC_TEST_GROUP_DATA(rect_pack) {
    rc_arena arena;
    rc_arena scratch;
};


RC_TEST_GROUP_INIT(rect_pack, fix)
{
    fix->arena = rc_arena_make_default();
    fix->scratch = rc_arena_make_default();
    rc_memset(rc_arena_alloc(&fix->arena, DIRTY_BYTES), 0x5a, DIRTY_BYTES);
    rc_arena_reset(&fix->arena);
}


RC_TEST_GROUP_DEINIT(rect_pack, fix)
{
    rc_arena_release(&fix->scratch);
    rc_arena_release(&fix->arena);
}


// ---- helpers ----

// The box a packed rectangle takes, grown by the spacing to the right and below. Two of them that
// don't overlap are at least the spacing apart.
static rc_box2i grown_box(rc_vec2i position, rc_vec2i size, int32_t spacing)
{
    return rc_box2i_make_pos_size(position, rc_vec2i_add(size, rc_vec2i_make(spacing, spacing)));
}


// True if size takes no room.
static bool is_empty_size(rc_vec2i size)
{
    return size.x == 0 || size.y == 0;
}


// Check that rectangle j, unless it takes no room, is at least spacing from grown, another's
// grown box.
static void check_apart(rc_view_vec2i sizes, rc_view_vec2i positions, uint32_t j, rc_box2i grown, int32_t spacing)
{
    rc_vec2i size = rc_view_vec2i_get(sizes, j);

    if (is_empty_size(size)) {
        return;
    }

    RC_CHECK_FALSE(rc_box2i_intersects(grown_box(rc_view_vec2i_get(positions, j), size, spacing), grown));
}


// Check that rectangle i, unless it takes no room, is inside bounds and at least spacing from each
// rectangle before it.
static void check_placed(rc_view_vec2i sizes, rc_view_vec2i positions, uint32_t i, rc_box2i bounds, int32_t spacing)
{
    rc_vec2i size = rc_view_vec2i_get(sizes, i);

    if (is_empty_size(size)) {
        return;
    }

    RC_CHECK_TRUE(rc_box2i_contains(bounds, rc_box2i_make_pos_size(rc_view_vec2i_get(positions, i), size)));
    for (uint32_t j = 0; j < i; j++) {
        check_apart(sizes, positions, j, grown_box(rc_view_vec2i_get(positions, i), size, spacing), spacing);
    }
}


// Check that every packed rectangle is inside the container and at least spacing from the rest.
static void check_packing(rc_view_vec2i sizes, rc_rect_pack_result result, rc_vec2i container, int32_t spacing)
{
    rc_box2i bounds = rc_box2i_make_pos_size(rc_vec2i_make_zero(), container);

    RC_CHECK_TRUE(result.packed);
    RC_CHECK(result.positions.num, ==, sizes.num);
    for (uint32_t i = 0; i < sizes.num; i++) {
        check_placed(sizes, result.positions, i, bounds, spacing);
    }
}


// num squares of side side.
static rc_span_vec2i squares(uint32_t num, int32_t side, rc_arena *arena)
{
    rc_span_vec2i sizes = rc_span_vec2i_make(num, arena);

    for (uint32_t i = 0; i < num; i++) {
        rc_span_vec2i_set(sizes, i, rc_vec2i_make(side, side));
    }

    return sizes;
}


// num sizes 10 wide, of heights from 1 to 9 in a muddled order.
static rc_span_vec2i ten_wide(uint32_t num, rc_arena *arena)
{
    rc_span_vec2i sizes = rc_span_vec2i_make(num, arena);

    for (uint32_t i = 0; i < num; i++) {
        rc_span_vec2i_set(sizes, i, rc_vec2i_make(10, 1 + (int32_t)((i * 7) % 9)));
    }

    return sizes;
}


// A random side from 1 to most, or now and then 0.
static int32_t random_side(rc_random *random, uint32_t most)
{
    uint32_t draw = rc_random_next(random);

    if (draw % 32 == 0) {
        return 0;
    }

    return (int32_t)(1 + (draw >> 5) % most);
}


// num random sizes, each side from 1 to most, with a few that take no room.
static rc_span_vec2i random_sizes(rc_random *random, uint32_t num, uint32_t most, rc_arena *arena)
{
    rc_span_vec2i sizes = rc_span_vec2i_make(num, arena);

    for (uint32_t i = 0; i < num; i++) {
        int32_t width = random_side(random, most);
        int32_t height = random_side(random, most);

        rc_span_vec2i_set(sizes, i, rc_vec2i_make(width, height));
    }

    return sizes;
}


// The size at index of a set of num with no two longest sides the same: those are 1 to num, in a
// shuffled order, with some sizes wide and some tall.
static rc_vec2i distinct_size(uint32_t index, uint32_t num)
{
    int32_t longer = (int32_t)((index * 7919u) % num) + 1;
    int32_t shorter = 1 + (int32_t)((index * 53u) % (uint32_t)longer);

    if (index & 1) {
        return rc_vec2i_make(longer, shorter);
    }

    return rc_vec2i_make(shorter, longer);
}


// num sizes with no two longest sides the same.
static rc_span_vec2i distinct_sizes(uint32_t num, rc_arena *arena)
{
    rc_span_vec2i sizes = rc_span_vec2i_make(num, arena);

    for (uint32_t i = 0; i < num; i++) {
        rc_span_vec2i_set(sizes, i, distinct_size(i, num));
    }

    return sizes;
}


// hash, an FNV-1a hash, with value's bytes added, little-endian.
static uint32_t hash_u32(uint32_t hash, uint32_t value)
{
    for (uint32_t byte = 0; byte < 4; byte++) {
        hash = (hash ^ ((value >> (8 * byte)) & 255u)) * 16777619u;
    }

    return hash;
}


// The FNV-1a hash of the positions' bytes, x then y, each little-endian.
static uint32_t hash_positions(rc_view_vec2i positions)
{
    uint32_t hash = 2166136261u;

    for (uint32_t i = 0; i < positions.num; i++) {
        rc_vec2i position = rc_view_vec2i_get(positions, i);

        hash = hash_u32(hash_u32(hash, (uint32_t)position.x), (uint32_t)position.y);
    }

    return hash;
}


// ---- placing ----

RC_TEST_STEP(rect_pack, an_empty_set_packs, fix)
{
    rc_rect_pack_result result = rc_rect_pack((rc_view_vec2i) {0}, rc_vec2i_make(16, 16), 1, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(result.packed);
    RC_CHECK(result.positions.num, ==, 0u);
}


RC_TEST_STEP(rect_pack, an_empty_set_packs_into_an_empty_container, fix)
{
    rc_rect_pack_result result = rc_rect_pack((rc_view_vec2i) {0}, rc_vec2i_make_zero(), 0, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(result.packed);
}


RC_TEST_STEP(rect_pack, sizes_taking_no_room_pack_into_an_empty_container, fix)
{
    rc_vec2i sizes[] = {{0, 5}, {5, 0}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_rect_pack_result result = rc_rect_pack(view, rc_vec2i_make_zero(), 1, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(result.packed);
    RC_CHECK(rc_view_vec2i_get(result.positions, 0), ==, rc_vec2i_make_zero());
    RC_CHECK(rc_view_vec2i_get(result.positions, 1), ==, rc_vec2i_make_zero());
}


RC_TEST_STEP(rect_pack, one_fills_the_container, fix)
{
    rc_vec2i sizes[] = {{40, 30}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_rect_pack_result result = rc_rect_pack(view, rc_vec2i_make(40, 30), 5, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(result.packed);
    RC_CHECK(rc_view_vec2i_get(result.positions, 0), ==, rc_vec2i_make_zero());
}


RC_TEST_STEP(rect_pack, squares_tile_the_container, fix)
{
    rc_span_vec2i sizes = squares(16, 25, &fix->scratch);
    rc_rect_pack_result result = rc_rect_pack(sizes.view, rc_vec2i_make(100, 100), 0, &fix->arena, fix->scratch);

    check_packing(sizes.view, result, rc_vec2i_make(100, 100), 0);
}


RC_TEST_STEP(rect_pack, the_longest_side_goes_first, fix)
{
    rc_vec2i sizes[] = {{10, 10}, {60, 20}, {20, 50}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_rect_pack_result result = rc_rect_pack(view, rc_vec2i_make(100, 100), 0, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(result.packed);
    RC_CHECK(rc_view_vec2i_get(result.positions, 1), ==, rc_vec2i_make_zero());
}


// Every size is 10 wide, so in a container 10 wide they stack, in the order given.
RC_TEST_STEP(rect_pack, the_same_longest_side_goes_in_the_order_given, fix)
{
    rc_span_vec2i sizes = ten_wide(24, &fix->scratch);
    rc_rect_pack_result result = rc_rect_pack(sizes.view, rc_vec2i_make(10, 1000), 0, &fix->arena, fix->scratch);
    int32_t top = 0;

    RC_CHECK_TRUE(result.packed);
    for (uint32_t i = 0; i < sizes.num; i++) {
        RC_CHECK(rc_view_vec2i_get(result.positions, i), ==, rc_vec2i_make(0, top));
        top += rc_span_vec2i_get(sizes, i).y;
    }
}


// With 70x70 placed, the free space is a 30x100 strip to the right and a 100x30 one below. A 30x20
// leaves no gap across the right strip and 10 down the lower one, and a 20x30 the reverse, so each
// takes the strip it fills exactly in one direction.
RC_TEST_STEP(rect_pack, best_short_side_fit, fix)
{
    rc_vec2i wide[] = {{70, 70}, {30, 20}};
    rc_vec2i tall[] = {{70, 70}, {20, 30}};
    rc_view_vec2i wide_view = RC_VIEW(wide);
    rc_view_vec2i tall_view = RC_VIEW(tall);
    rc_rect_pack_result right = rc_rect_pack(wide_view, rc_vec2i_make(100, 100), 0, &fix->arena, fix->scratch);
    rc_rect_pack_result below = rc_rect_pack(tall_view, rc_vec2i_make(100, 100), 0, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(right.packed);
    RC_CHECK_TRUE(below.packed);
    RC_CHECK(rc_view_vec2i_get(right.positions, 1), ==, rc_vec2i_make(70, 0));
    RC_CHECK(rc_view_vec2i_get(below.positions, 1), ==, rc_vec2i_make(0, 70));
}


// With 60x60 placed, a 40x40 fills the width of the 40x100 strip to the right and the height of
// the 100x40 one below, fitting both equally well. The right strip is cut out first, so it goes in
// that one.
RC_TEST_STEP(rect_pack, equal_fits_go_to_the_first_free_rectangle, fix)
{
    rc_vec2i sizes[] = {{60, 60}, {40, 40}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_rect_pack_result result = rc_rect_pack(view, rc_vec2i_make(100, 100), 0, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(result.packed);
    RC_CHECK(rc_view_vec2i_get(result.positions, 1), ==, rc_vec2i_make(60, 0));
}


RC_TEST_STEP(rect_pack, empty_sizes_take_no_room, fix)
{
    rc_vec2i sizes[] = {{0, 5}, {20, 20}, {5, 0}, {0, 0}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_rect_pack_result result = rc_rect_pack(view, rc_vec2i_make(20, 20), 3, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(result.packed);
    for (uint32_t i = 0; i < RC_COUNT(sizes); i++) {
        RC_CHECK(rc_view_vec2i_get(result.positions, i), ==, rc_vec2i_make_zero());
    }
}


// A small set, by hand: each position is where the old packer put it.
RC_TEST_STEP(rect_pack, a_small_set_goes_where_expected, fix)
{
    rc_vec2i sizes[] = {{40, 30}, {30, 31}, {20, 50}, {10, 9}, {25, 5}, {12, 33}, {7, 8}};
    rc_vec2i expected[] = {{21, 0}, {34, 31}, {0, 0}, {0, 51}, {65, 0}, {21, 31}, {11, 51}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_view_vec2i expected_view = RC_VIEW(expected);
    rc_rect_pack_result result = rc_rect_pack(view, rc_vec2i_make(96, 64), 1, &fix->arena, fix->scratch);

    check_packing(view, result, rc_vec2i_make(96, 64), 1);
    RC_CHECK(expected_view.num, ==, view.num);
    for (uint32_t i = 0; i < view.num; i++) {
        RC_CHECK(rc_view_vec2i_get(result.positions, i), ==, rc_view_vec2i_get(expected_view, i));
    }
}


// 200 sizes in 2048x1024, whose positions hash to what the old packer's do. The same hash on every
// target shows they all pack alike.
RC_TEST_STEP(rect_pack, many_sizes_go_where_expected, fix)
{
    rc_span_vec2i sizes = distinct_sizes(200, &fix->scratch);
    rc_rect_pack_result tight = rc_rect_pack(sizes.view, rc_vec2i_make(2048, 1024), 0, &fix->arena, fix->scratch);
    rc_rect_pack_result spaced = rc_rect_pack(sizes.view, rc_vec2i_make(2048, 1024), 2, &fix->arena, fix->scratch);

    check_packing(sizes.view, tight, rc_vec2i_make(2048, 1024), 0);
    check_packing(sizes.view, spaced, rc_vec2i_make(2048, 1024), 2);
    RC_CHECK(hash_positions(tight.positions), ==, 0xbf3b39ceu);
    RC_CHECK(hash_positions(spaced.positions), ==, 0x7649b3b1u);
}


// ---- spacing ----

RC_TEST_STEP(rect_pack, spacing_comes_between_rectangles, fix)
{
    rc_vec2i sizes[] = {{10, 10}, {10, 10}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_rect_pack_result fits = rc_rect_pack(view, rc_vec2i_make(22, 10), 2, &fix->arena, fix->scratch);
    rc_rect_pack_result too_tight = rc_rect_pack(view, rc_vec2i_make(21, 10), 2, &fix->arena, fix->scratch);

    check_packing(view, fits, rc_vec2i_make(22, 10), 2);
    RC_CHECK_FALSE(too_tight.packed);
}


RC_TEST_STEP(rect_pack, spacing_is_not_needed_at_the_edges, fix)
{
    rc_span_vec2i sizes = squares(4, 8, &fix->scratch);
    rc_rect_pack_result result = rc_rect_pack(sizes.view, rc_vec2i_make(20, 20), 4, &fix->arena, fix->scratch);

    check_packing(sizes.view, result, rc_vec2i_make(20, 20), 4);
}


// ---- not fitting ----

RC_TEST_STEP(rect_pack, too_wide_does_not_fit, fix)
{
    rc_vec2i sizes[] = {{5, 5}, {33, 1}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_rect_pack_result result = rc_rect_pack(view, rc_vec2i_make(32, 32), 0, &fix->arena, fix->scratch);

    RC_CHECK_FALSE(result.packed);
    RC_CHECK(result.positions.num, ==, 0u);
}


RC_TEST_STEP(rect_pack, too_tall_does_not_fit, fix)
{
    rc_vec2i sizes[] = {{5, 5}, {1, 33}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_rect_pack_result result = rc_rect_pack(view, rc_vec2i_make(32, 32), 0, &fix->arena, fix->scratch);

    RC_CHECK_FALSE(result.packed);
    RC_CHECK(result.positions.num, ==, 0u);
}


RC_TEST_STEP(rect_pack, too_much_area_does_not_fit, fix)
{
    rc_vec2i sizes[] = {{50, 50}, {50, 50}, {50, 50}, {50, 50}, {50, 50}};
    rc_view_vec2i view = RC_VIEW(sizes);

    RC_CHECK_FALSE(rc_rect_pack(view, rc_vec2i_make(100, 100), 0, &fix->arena, fix->scratch).packed);
}


RC_TEST_STEP(rect_pack, a_size_does_not_fit_a_zero_width_container, fix)
{
    rc_vec2i sizes[] = {{1, 1}};
    rc_view_vec2i view = RC_VIEW(sizes);

    RC_CHECK_FALSE(rc_rect_pack(view, rc_vec2i_make(0, 10), 2, &fix->arena, fix->scratch).packed);
}


RC_TEST_STEP(rect_pack, failing_leaves_the_arena_as_it_was, fix)
{
    rc_vec2i sizes[] = {{8, 8}, {8, 8}, {8, 8}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_arena_mark before = rc_arena_save(&fix->arena);
    rc_rect_pack_result result = rc_rect_pack(view, rc_vec2i_make(16, 8), 0, &fix->arena, fix->scratch);
    rc_arena_mark after = rc_arena_save(&fix->arena);

    RC_CHECK_FALSE(result.packed);
    RC_CHECK(after.chunk, ==, before.chunk);
    RC_CHECK(after.top, ==, before.top);
}


// Failing late, after placing thousands, with positions too many for the arena's chunk, so that
// they take a chunk of their own, still leaves the arena as it was.
RC_TEST_STEP(rect_pack, failing_late_leaves_the_arena_as_it_was, fix)
{
    enum { COUNT = 20000, SIDE = 100 };
    rc_span_vec2i sizes = squares(COUNT, 1, &fix->scratch);
    rc_arena_mark before = rc_arena_save(&fix->arena);

    RC_CHECK_FALSE(rc_rect_pack(sizes.view, rc_vec2i_make(SIDE, SIDE), 0, &fix->arena, fix->scratch).packed);
    RC_CHECK(rc_arena_save(&fix->arena).chunk, ==, before.chunk);
    RC_CHECK(rc_arena_save(&fix->arena).top, ==, before.top);
}


// ---- limits ----

// The grown box reaches INT32_MAX - 1 here, and nothing overflows.
RC_TEST_STEP(rect_pack, the_largest_sizes, fix)
{
    rc_vec2i sizes[] = {{RC_RECT_PACK_MAX_SIZE, RC_RECT_PACK_MAX_SIZE}};
    rc_view_vec2i view = RC_VIEW(sizes);
    rc_vec2i most = rc_vec2i_make(RC_RECT_PACK_MAX_SIZE, RC_RECT_PACK_MAX_SIZE);
    rc_rect_pack_result result = rc_rect_pack(view, most, RC_RECT_PACK_MAX_SIZE, &fix->arena, fix->scratch);

    RC_CHECK_TRUE(result.packed);
    RC_CHECK(rc_view_vec2i_get(result.positions, 0), ==, rc_vec2i_make_zero());
}


// ---- many ----

// Random sets, some of which fit and some not, each checked for overlaps where it fits.
RC_TEST_STEP(rect_pack, random_sets_never_overlap, fix)
{
    enum { SETS = 200, MOST_SIZES = 120, MOST_SIDE = 24, SPACINGS = 4, SIDE = 128 };
    rc_random random = rc_random_make(1234);
    uint32_t packed = 0;

    for (uint32_t set = 0; set < SETS; set++) {
        rc_span_vec2i sizes = random_sizes(&random, 1 + rc_random_next(&random) % MOST_SIZES, MOST_SIDE, &fix->scratch);
        int32_t spacing = (int32_t)(rc_random_next(&random) % SPACINGS);
        rc_vec2i container = rc_vec2i_make(SIDE << (rc_random_next(&random) % 2), SIDE);
        rc_rect_pack_result result = rc_rect_pack(sizes.view, container, spacing, &fix->arena, fix->scratch);

        if (result.packed) {
            check_packing(sizes.view, result, container, spacing);
            packed++;
        }

        rc_arena_reset(&fix->arena);
        rc_arena_reset(&fix->scratch);
    }

    // Both outcomes are exercised
    RC_CHECK(packed, >, SETS / 4u);
    RC_CHECK(packed, <, SETS);
}


// Enough rectangles that a free list which kept rectangles inside others would grow past bearing.
RC_TEST_STEP(rect_pack, thousands_of_sizes_pack, fix)
{
    rc_random random = rc_random_make(99);
    rc_span_vec2i sizes = random_sizes(&random, 2000, 32, &fix->scratch);
    rc_rect_pack_result result = rc_rect_pack(sizes.view, rc_vec2i_make(1024, 1024), 1, &fix->arena, fix->scratch);

    check_packing(sizes.view, result, rc_vec2i_make(1024, 1024), 1);
}


// A set that tiles its container exactly packs, however it is ordered: halves, quarters, eighths
// and so on of a square, each a power of two, go in largest first and leave no gaps.
RC_TEST_STEP(rect_pack, powers_of_two_fill_the_container, fix)
{
    rc_vec2i sizes[] = {{64, 32}, {8, 8}, {32, 32}, {16, 16}, {16, 16}, {8, 8}, {16, 8}, {16, 16}};
    rc_view_vec2i view = RC_VIEW(sizes);

    check_packing(view, rc_rect_pack(view, rc_vec2i_make(64, 64), 0, &fix->arena, fix->scratch), rc_vec2i_make(64, 64), 0);
}
