// test_arena_asan.c
//
// Tests that under AddressSanitizer, the arena poisons all that is not allocated, so any use of it
// is reported. In a build without the sanitizer there are none.

#include "richc/arena.h"

#include "asan.h"
#include "richc/mem.h"
#include "richc/test.h"

#if RC_ASAN

enum {
    PAGE = 65536
};

// True if every one of the size bytes at p may be used.
static bool is_usable(const uint8_t *p, uint32_t size)
{
    for (uint32_t i = 0; i < size; i++) {
        if (rc_asan_is_poisoned(p + i)) {
            return false;
        }
    }

    return true;
}


// True if none of the size bytes at p may be used.
static bool is_poisoned(const uint8_t *p, uint32_t size)
{
    for (uint32_t i = 0; i < size; i++) {
        if (!rc_asan_is_poisoned(p + i)) {
            return false;
        }
    }

    return true;
}


// Allocate size bytes in scratch, returning where they were.
static uint8_t *leave_in_scratch(uint32_t size, rc_arena scratch)
{
    return rc_arena_alloc(&scratch, size);
}

// ---- the tests' arena ----

RC_TEST_GROUP_DATA(arena_asan) {
    rc_arena a;
};


RC_TEST_GROUP_INIT(arena_asan, fix)
{
    fix->a = rc_arena_make_default();
}


RC_TEST_GROUP_DEINIT(arena_asan, fix)
{
    rc_arena_release(&fix->a);
}

// ---- allocations ----

RC_TEST_STEP(arena_asan, allocations_end_to_the_byte, fix)
{
    for (uint32_t size = 1; size <= 40; size++) {
        uint8_t *p = rc_arena_alloc(&fix->a, size);

        RC_CHECK_TRUE(is_usable(p, size));
        RC_CHECK_TRUE(is_poisoned(p + size, 64));
    }
}


RC_TEST_STEP(arena_asan, the_next_allocation_leaves_the_gap_poisoned, fix)
{
    uint8_t *p = rc_arena_alloc(&fix->a, 3);
    uint8_t *q = rc_arena_alloc_aligned(&fix->a, 100, 256);

    RC_CHECK_TRUE(is_usable(p, 3));
    RC_CHECK_TRUE(is_poisoned(p + 3, (uint32_t)(q - p) - 3));
    RC_CHECK_TRUE(is_usable(q, 100));
}


RC_TEST_STEP(arena_asan, resizing_in_place_moves_the_end, fix)
{
    uint8_t *p = rc_arena_alloc(&fix->a, 20);

    RC_CHECK_TRUE(rc_arena_realloc(&fix->a, p, 20, 3 * PAGE + 5) == p);
    RC_CHECK_TRUE(is_usable(p, 3 * PAGE + 5));
    RC_CHECK_TRUE(is_poisoned(p + 3 * PAGE + 5, 64));
    RC_CHECK_TRUE(rc_arena_realloc(&fix->a, p, 3 * PAGE + 5, 7) == p);
    RC_CHECK_TRUE(is_usable(p, 7));
    RC_CHECK_TRUE(is_poisoned(p + 7, 3 * PAGE));
}


RC_TEST_STEP(arena_asan, resizing_what_is_not_last_moves_the_end, fix)
{
    uint8_t *p = rc_arena_alloc(&fix->a, 40);

    (void)rc_arena_alloc(&fix->a, 16);

    // 45 rounds up to the same 48 bytes, so it stays put, as shrinking does
    RC_CHECK_TRUE(rc_arena_realloc(&fix->a, p, 40, 45) == p);
    RC_CHECK_TRUE(is_usable(p, 45));
    RC_CHECK_TRUE(is_poisoned(p + 45, 3));
    RC_CHECK_TRUE(rc_arena_realloc(&fix->a, p, 45, 10) == p);
    RC_CHECK_TRUE(is_usable(p, 10));
    RC_CHECK_TRUE(is_poisoned(p + 10, 38));
}


RC_TEST_STEP(arena_asan, moving_poisons_what_was_left_behind, fix)
{
    uint8_t *p = rc_arena_alloc(&fix->a, 40);
    uint8_t *next = rc_arena_alloc(&fix->a, 16);
    uint8_t *q = rc_arena_realloc(&fix->a, p, 40, 100);

    RC_CHECK_TRUE(q != p);
    RC_CHECK_TRUE(is_usable(q, 100));
    RC_CHECK_TRUE(is_poisoned(p, 48));
    RC_CHECK_TRUE(is_usable(next, 16));
}

// ---- giving memory back ----

RC_TEST_STEP(arena_asan, freed_memory_is_poisoned, fix)
{
    uint8_t *kept = rc_arena_alloc(&fix->a, 16);
    uint8_t *freed = rc_arena_alloc(&fix->a, 100);

    RC_CHECK_TRUE(rc_arena_free(&fix->a, freed, 100));
    RC_CHECK_TRUE(is_usable(kept, 16));
    RC_CHECK_TRUE(is_poisoned(freed, 100));
}


RC_TEST_STEP(arena_asan, reset_poisons_every_chunk, fix)
{
    rc_arena blocker = rc_arena_make_default();
    uint8_t *first = rc_arena_alloc(&fix->a, 100);
    uint8_t *second = rc_arena_alloc(&fix->a, PAGE);
    uint8_t *third = rc_arena_alloc(&fix->a, 2 * PAGE);

    rc_arena_reset(&fix->a);
    RC_CHECK_TRUE(is_poisoned(first, 100));
    RC_CHECK_TRUE(is_poisoned(second, PAGE));
    RC_CHECK_TRUE(is_poisoned(third, 2 * PAGE));
    rc_arena_release(&blocker);
}


RC_TEST_STEP(arena_asan, restore_poisons_only_what_came_after, fix)
{
    uint8_t *before = rc_arena_alloc(&fix->a, 13);
    rc_arena_mark mark = rc_arena_save(&fix->a);
    uint8_t *after = rc_arena_alloc(&fix->a, 1000);

    rc_arena_restore(&fix->a, mark);
    RC_CHECK_TRUE(is_usable(before, 13));
    RC_CHECK_TRUE(is_poisoned(after, 1000));
}


RC_TEST_STEP(arena_asan, released_memory_is_poisoned, fix)
{
    (void)fix;
    rc_arena a = rc_arena_make_default();
    uint8_t *p = rc_arena_alloc(&a, 3 * PAGE);

    rc_arena_release(&a);
    RC_CHECK_TRUE(is_poisoned(p, 3 * PAGE));

    // Its pages come back poisoned but for what is allocated
    a = rc_arena_make(2 * PAGE);
    uint8_t *q = rc_arena_alloc(&a, 10);

    RC_CHECK_TRUE(is_usable(q, 10));
    RC_CHECK_TRUE(is_poisoned(q + 10, PAGE));
    rc_arena_release(&a);
}

// ---- scratch ----

RC_TEST_STEP(arena_asan, what_scratch_left_is_poisoned_by_the_next_allocation, fix)
{
    uint8_t *left = leave_in_scratch(1000, fix->a);
    uint8_t *p = rc_arena_alloc(&fix->a, 100);

    RC_CHECK_TRUE(p == left);
    RC_CHECK_TRUE(is_usable(p, 100));
    RC_CHECK_TRUE(is_poisoned(left + 100, 900));
}


RC_TEST_STEP(arena_asan, what_scratch_left_in_another_chunk_is_poisoned_too, fix)
{
    rc_arena blocker = rc_arena_make_default();
    uint8_t *left = leave_in_scratch(3 * PAGE, fix->a);

    RC_CHECK_TRUE(is_usable(left, 3 * PAGE));
    (void)rc_arena_alloc(&fix->a, 100);
    RC_CHECK_TRUE(is_poisoned(left, 3 * PAGE));
    rc_arena_release(&blocker);
}


// Allocating from a copy that is out of date is the mistake of passing one arena as both arena and
// scratch: the two overwrite each other.
RC_TEST_STEP(arena_asan, a_copy_out_of_date_poisons_what_came_after_it, fix)
{
    rc_arena scratch = fix->a;
    uint8_t *result = rc_arena_alloc(&fix->a, 1000);

    (void)rc_arena_alloc(&scratch, 16);
    RC_CHECK_TRUE(is_poisoned(result + 16, 984));
}

#endif // RC_ASAN
