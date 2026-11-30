// test_future.c
//
// Tests for typed futures, made by richc/thread/future.template.h. Most run once with no workers,
// where the test's own thread runs every task, and again with one worker and with several, as the
// scheduler's own tests do. Tasks never check anything themselves: they return what they saw, and
// the test checks it on its own thread, having first got every future it started, so no task is
// left pending in a frame a failing check leaves.
//
// wasm without threads cannot start workers or other threads, so only the runs without them
// happen there.

#include "richc/array/u32.h"
#include "richc/test.h"
#include "richc/thread/thread.h"

// A result too big for a register, and one aligned past what arenas give by default, which fills
// its alignment so it needs no padding.
typedef struct big_result {
    uint8_t bytes[1024];
} big_result;

typedef struct aligned_result {
    alignas(64) uint32_t words[16];
} aligned_result;

#define RC_FUTURE_TYPE uint8_t
#define RC_FUTURE_NAME u8
#include "richc/thread/future.template.h"

#define RC_FUTURE_TYPE uint32_t
#define RC_FUTURE_NAME u32
#include "richc/thread/future.template.h"

#define RC_FUTURE_TYPE double
#define RC_FUTURE_NAME f64
#include "richc/thread/future.template.h"

#define RC_FUTURE_TYPE big_result
#include "richc/thread/future.template.h"

#define RC_FUTURE_TYPE aligned_result
#include "richc/thread/future.template.h"

#if defined(__wasm__) && !defined(__wasm_atomics__)
#  define RC_TEST_THREADS RC_TEST_STEP_SKIP
static const uint32_t thread_counts[] = {RC_SCHEDULER_NO_THREADS};
#else
#  define RC_TEST_THREADS RC_TEST_STEP
static const uint32_t thread_counts[] = {RC_SCHEDULER_NO_THREADS, 1, 3};
#endif

enum {
    CHAIN = 50,
    MANY = 200,
    PARTS = 8
};

// What a task returns if something it came after had not finished.
static const uint32_t not_ready = UINT32_MAX;

// Whether a test has the scheduler set up, so the fixture can stop it if the test fails.
static bool scheduler_running;

RC_TEST_GROUP_DATA(future) {
    rc_arena arena;   // the scheduler's
    rc_arena tasks;   // for the tasks the test starts, and their results
};


RC_TEST_GROUP_INIT(future, fix)
{
    *fix = (RC_TEST_GROUP_DATA(future)) {
        .arena = rc_arena_make_default(),
        .tasks = rc_arena_make_default()
    };
}


RC_TEST_GROUP_DEINIT(future, fix)
{
    if (scheduler_running) {
        rc_scheduler_deinit();
        scheduler_running = false;
    }

    rc_arena_release(&fix->tasks);
    rc_arena_release(&fix->arena);
}


// Set the scheduler up in arena with threads workers, checking every worker started.
static void start_scheduler(rc_arena *arena, uint32_t threads)
{
    rc_scheduler_desc desc = {.threads = threads};
    bool started = rc_scheduler_init(&desc, arena);

    scheduler_running = true;
    RC_CHECK_TRUE(started);
}


static void stop_scheduler(void)
{
    rc_scheduler_deinit();
    scheduler_running = false;
}


// Run check once for each number of workers, each time with a scheduler and arenas of its own.
static void for_each_thread_count(void (*check)(rc_arena *tasks), RC_TEST_GROUP_DATA(future) *fix)
{
    for (uint32_t i = 0; i < RC_COUNT(thread_counts); i++) {
        start_scheduler(&fix->arena, thread_counts[i]);
        check(&fix->tasks);
        stop_scheduler();
        rc_arena_reset(&fix->arena);
        rc_arena_reset(&fix->tasks);
    }
}


// A copy of value in tasks, for a task's context.
static uint32_t *keep_u32(uint32_t value, rc_arena *tasks)
{
    uint32_t *kept = rc_arena_alloc(tasks, sizeof(*kept));

    *kept = value;
    return kept;
}


// ---- tasks for the tests ----

static uint8_t return_seven(void *ctx)
{
    (void)ctx;
    return 7;
}


static uint32_t triple(void *ctx)
{
    return 3 * *(const uint32_t *)ctx;
}


static double halve(void *ctx)
{
    return *(const double *)ctx / 2.0;
}


static void do_nothing(void *ctx)
{
    (void)ctx;
}


// A big result, every byte of which follows from the seed at ctx.
static big_result fill_big(void *ctx)
{
    uint8_t seed = *(const uint8_t *)ctx;
    big_result result = {0};

    for (uint32_t i = 0; i < RC_COUNT(result.bytes); i++) {
        result.bytes[i] = (uint8_t)(seed + i * 7);
    }

    return result;
}


// Whether result is what fill_big makes from seed.
static bool is_filled_from(const big_result *result, uint8_t seed)
{
    for (uint32_t i = 0; i < RC_COUNT(result->bytes); i++) {
        if (result->bytes[i] != (uint8_t)(seed + i * 7)) {
            return false;
        }
    }

    return true;
}


static aligned_result return_aligned(void *ctx)
{
    (void)ctx;
    return (aligned_result) {.words = {0xA11u}};
}


// ---- results ----

static void check_results_of_every_size(rc_arena *tasks)
{
    uint32_t three = 3;
    double five = 5.0;
    uint8_t seed = 0x5A;
    uint8_t small = rc_future_u8_get(rc_task_u8_run(return_seven, NULL, tasks));
    uint32_t word = rc_future_u32_get(rc_task_u32_run(triple, &three, tasks));
    double real = rc_future_f64_get(rc_task_f64_run(halve, &five, tasks));
    big_result big = rc_future_big_result_get(rc_task_big_result_run(fill_big, &seed, tasks));

    RC_CHECK(small, ==, 7u);
    RC_CHECK(word, ==, 9u);
    RC_CHECK(real, ==, 2.5);
    RC_CHECK_TRUE(is_filled_from(&big, seed));
}


RC_TEST_STEP(future, results_of_every_size_come_back, fix)
{
    for_each_thread_count(check_results_of_every_size, fix);
}


// An aligned result, started just after a 16-byte allocation in tasks, which leaves the arena
// off the result's alignment at least one time in two.
static rc_future_aligned_result run_aligned_after_a_little(rc_arena *tasks)
{
    (void)rc_arena_alloc(tasks, 16);
    return rc_task_aligned_result_run(return_aligned, NULL, tasks);
}


static void check_results_keep_their_alignment(rc_arena *tasks)
{
    rc_future_aligned_result first = run_aligned_after_a_little(tasks);
    rc_future_aligned_result second = run_aligned_after_a_little(tasks);
    aligned_result first_result = rc_future_aligned_result_get(first);
    aligned_result second_result = rc_future_aligned_result_get(second);

    RC_CHECK(first_result.words[0], ==, 0xA11u);
    RC_CHECK(second_result.words[0], ==, 0xA11u);
    RC_CHECK((uint32_t)((uintptr_t)first.any.value_ % alignof(aligned_result)), ==, 0u);
    RC_CHECK((uint32_t)((uintptr_t)second.any.value_ % alignof(aligned_result)), ==, 0u);
}


RC_TEST_STEP(future, results_keep_their_alignment, fix)
{
    for_each_thread_count(check_results_keep_their_alignment, fix);
}


static void check_get_again_and_on_a_copy(rc_arena *tasks)
{
    rc_future_u32 f = rc_task_u32_run(triple, keep_u32(4, tasks), tasks);
    rc_future_u32 copy = f;
    uint32_t first = rc_future_u32_get(f);
    uint32_t again = rc_future_u32_get(f);
    uint32_t from_copy = rc_future_u32_get(copy);

    RC_CHECK(first, ==, 12u);
    RC_CHECK(again, ==, 12u);
    RC_CHECK(from_copy, ==, 12u);
    RC_CHECK_TRUE(rc_future_u32_is_ready(copy));
}


RC_TEST_STEP(future, get_works_again_and_on_copies, fix)
{
    for_each_thread_count(check_get_again_and_on_a_copy, fix);
}


static void check_ready_once_run(rc_arena *tasks)
{
    rc_future_u8 f = rc_task_u8_run(return_seven, NULL, tasks);

    RC_CHECK_FALSE(rc_future_u8_is_ready(f));
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_TRUE(rc_future_u8_is_ready(f));
    RC_CHECK(rc_future_u8_get(f), ==, 7u);
    RC_CHECK_FALSE(rc_scheduler_help());
}


RC_TEST_STEP(future, a_typed_future_is_ready_once_its_task_has_run, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS);
    check_ready_once_run(&fix->tasks);
    stop_scheduler();
}


static void check_an_untyped_future_has_no_result(rc_arena *tasks)
{
    rc_future f = rc_task_run(do_nothing, NULL, tasks);

    rc_future_wait(f);
    RC_CHECK_TRUE(f.value_ == NULL);
}


RC_TEST_STEP(future, an_untyped_future_has_no_result, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS);
    check_an_untyped_future_has_no_result(&fix->tasks);
    stop_scheduler();
}


// Stop the scheduler, passing f on.
static rc_future_u32 stop_passing_on(rc_future_u32 f)
{
    stop_scheduler();
    return f;
}


// A typed future whose task nothing has run when the scheduler stops, so deinit runs it.
static rc_future_u32 start_then_stop(uint32_t input, RC_TEST_GROUP_DATA(future) *fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS);
    return stop_passing_on(rc_task_u32_run(triple, keep_u32(input, &fix->tasks), &fix->tasks));
}


// Set the scheduler up again and start a typed task, which takes the slot old's task had.
static rc_future_u32 restart_with_a_task(rc_future_u32 old, RC_TEST_GROUP_DATA(future) *fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS);
    return rc_task_u32_run(triple, keep_u32(old.any.index_ + 7, &fix->tasks), &fix->tasks);
}


RC_TEST_STEP(future, a_result_outlives_the_scheduler_and_its_next_init, fix)
{
    rc_future_u32 old = start_then_stop(5, fix);
    rc_future_u32 young = restart_with_a_task(old, fix);
    bool old_ready = rc_future_u32_is_ready(old);
    bool young_ready = rc_future_u32_is_ready(young);
    uint32_t old_result = rc_future_u32_get(old);
    uint32_t young_result = rc_future_u32_get(young);

    stop_scheduler();
    RC_CHECK(young.any.index_, ==, old.any.index_);
    RC_CHECK_TRUE(old_ready);
    RC_CHECK_FALSE(young_ready);
    RC_CHECK(old_result, ==, 15u);
    RC_CHECK(young_result, ==, 3 * (old.any.index_ + 7));
}


// ---- tasks after typed tasks ----

// Two typed futures of different types, for a task after both. It reads their results only if
// they have finished, as they should have, and returns -1 if not.
typedef struct sum_inputs {
    rc_future_u32 whole;
    rc_future_f64 part;
} sum_inputs;


static double add_inputs(void *ctx)
{
    const sum_inputs *inputs = ctx;

    if (!rc_future_u32_is_ready(inputs->whole) || !rc_future_f64_is_ready(inputs->part)) {
        return -1.0;
    }

    return (double)rc_future_u32_get(inputs->whole) + rc_future_f64_get(inputs->part);
}


static void check_after_other_types(rc_arena *tasks)
{
    uint32_t two = 2;
    double three = 3.0;
    sum_inputs inputs = {
        .whole = rc_task_u32_run(triple, &two, tasks),
        .part = rc_task_f64_run(halve, &three, tasks)
    };
    rc_view_future both = RC_FUTURES(inputs.whole.any, inputs.part.any);
    double sum = rc_future_f64_get(rc_task_f64_run_after_multiple(add_inputs, &inputs, both, tasks));

    RC_CHECK(sum, ==, 7.5);
}


RC_TEST_STEP(future, a_typed_task_can_come_after_tasks_of_other_types, fix)
{
    for_each_thread_count(check_after_other_types, fix);
}


// A link in a chain of typed tasks, each one more than the one before, or not_ready for good once
// any link ran before the one before it finished.
typedef struct counting_link {
    rc_future_u32 before;
} counting_link;


static uint32_t one_more(void *ctx)
{
    const counting_link *link = ctx;
    uint32_t before = rc_future_u32_is_ready(link->before) ? rc_future_u32_get(link->before) : not_ready;

    return before == not_ready ? not_ready : before + 1;
}


static uint32_t return_zero(void *ctx)
{
    (void)ctx;
    return 0;
}


static void check_a_typed_chain(rc_arena *tasks)
{
    counting_link links[CHAIN] = {0};
    rc_future_u32 last = rc_task_u32_run(return_zero, NULL, tasks);

    for (uint32_t i = 0; i < CHAIN; i++) {
        links[i] = (counting_link) {.before = last};
        last = rc_task_u32_run_after(one_more, &links[i], last.any, tasks);
    }

    RC_CHECK(rc_future_u32_get(last), ==, (uint32_t)CHAIN);
}


RC_TEST_STEP(future, a_chain_passes_each_result_on, fix)
{
    for_each_thread_count(check_a_typed_chain, fix);
}


// The sum of every result in a view of typed futures, or not_ready if any had not finished.
static uint32_t add_all(void *ctx)
{
    const rc_view_future_u32 *futures = ctx;
    uint32_t total = 0;

    for (uint32_t i = 0; i < futures->num; i++) {
        rc_future_u32 f = rc_view_future_u32_get(*futures, i);

        if (!rc_future_u32_is_ready(f)) {
            return not_ready;
        }

        total += rc_future_u32_get(f);
    }

    return total;
}


// A task after every one of futures that adds up their results.
static rc_future_u32 sum_after(rc_view_future_u32 futures, rc_arena *tasks)
{
    rc_view_future_u32 *kept = rc_arena_alloc(tasks, sizeof(*kept));

    *kept = futures;
    return rc_task_u32_run_after_multiple(add_all, kept, rc_future_u32_view_any(futures), tasks);
}


static void check_after_a_view_of_typed_futures(rc_arena *tasks)
{
    rc_array_future_u32 futures = rc_array_future_u32_make(MANY, tasks);
    uint32_t expected = 0;

    for (uint32_t i = 0; i < MANY; i++) {
        rc_array_future_u32_push(&futures, rc_task_u32_run(triple, keep_u32(i, tasks), tasks), tasks);
        expected += 3 * i;
    }

    RC_CHECK(rc_future_u32_get(sum_after(futures.view, tasks)), ==, expected);
}


RC_TEST_STEP(future, a_task_can_come_after_a_view_of_typed_futures, fix)
{
    for_each_thread_count(check_after_a_view_of_typed_futures, fix);
}


RC_TEST(future, view_any_is_the_same_futures)
{
    uint32_t results[2] = {0};
    rc_future_u32 futures[2] = {
        {.any = {.gen_ = 3, .value_ = &results[0], .index_ = 30}},
        {.any = {.gen_ = 5, .value_ = &results[1], .index_ = 50}}
    };
    rc_view_future any = rc_future_u32_view_any(rc_view_future_u32_from_ptr(futures, RC_COUNT(futures)));

    RC_CHECK_TRUE(any.data == &futures[0].any);
    RC_CHECK(any.num, ==, 2u);
    RC_CHECK(rc_view_future_get(any, 0).gen_, ==, (uint64_t)3);
    RC_CHECK(rc_view_future_get(any, 0).index_, ==, 30u);
    RC_CHECK_TRUE(rc_view_future_get(any, 0).value_ == &results[0]);
    RC_CHECK(rc_view_future_get(any, 1).gen_, ==, (uint64_t)5);
    RC_CHECK(rc_view_future_get(any, 1).index_, ==, 50u);
    RC_CHECK_TRUE(rc_view_future_get(any, 1).value_ == &results[1]);
}


// An untyped task after a typed one, which records whether it had finished.
typedef struct mixed_after {
    rc_future before;
    bool saw_it_finished;
} mixed_after;


static void note_before_finished(void *ctx)
{
    mixed_after *after = ctx;

    after->saw_it_finished = rc_future_is_ready(after->before);
}


// A typed task after a list of futures, returning 1 if they had all finished, and not_ready if not.
static uint32_t one_if_before_finished(void *ctx)
{
    const rc_view_future *before = ctx;

    for (uint32_t i = 0; i < before->num; i++) {
        if (!rc_future_is_ready(rc_view_future_get(*before, i))) {
            return not_ready;
        }
    }

    return 1;
}


// An untyped task after a typed one, a typed task after an untyped one, and one after both.
static void check_typed_and_untyped_mix(rc_arena *tasks)
{
    rc_future_u32 typed = rc_task_u32_run(triple, keep_u32(1, tasks), tasks);
    mixed_after untyped_after = {.before = typed.any};
    rc_future untyped = rc_task_run_after(note_before_finished, &untyped_after, typed.any, tasks);
    rc_view_future just_untyped = RC_FUTURES(untyped);
    rc_view_future both = RC_FUTURES(typed.any, untyped);
    uint32_t after_untyped = rc_future_u32_get(rc_task_u32_run_after(one_if_before_finished, &just_untyped, untyped, tasks));
    uint32_t after_both = rc_future_u32_get(rc_task_u32_run_after_multiple(one_if_before_finished, &both, both, tasks));

    RC_CHECK_TRUE(untyped_after.saw_it_finished);
    RC_CHECK(after_untyped, ==, 1u);
    RC_CHECK(after_both, ==, 1u);
}


RC_TEST_STEP(future, typed_and_untyped_tasks_can_come_after_one_another, fix)
{
    for_each_thread_count(check_typed_and_untyped_mix, fix);
}


static void check_finished_and_zero_hold_nothing_back(rc_arena *tasks)
{
    rc_future_u8 done = rc_task_u8_run(return_seven, NULL, tasks);
    uint8_t first = rc_future_u8_get(done);
    uint8_t after_done = rc_future_u8_get(rc_task_u8_run_after(return_seven, NULL, done.any, tasks));
    uint8_t after_zero = rc_future_u8_get(rc_task_u8_run_after(return_seven, NULL, (rc_future) {0}, tasks));
    uint8_t after_nothing = rc_future_u8_get(rc_task_u8_run_after_multiple(return_seven, NULL, (rc_view_future) {0}, tasks));

    RC_CHECK(first, ==, 7u);
    RC_CHECK(after_done, ==, 7u);
    RC_CHECK(after_zero, ==, 7u);
    RC_CHECK(after_nothing, ==, 7u);
}


RC_TEST_STEP(future, finished_and_zero_futures_hold_a_typed_task_back_for_nothing, fix)
{
    for_each_thread_count(check_finished_and_zero_hold_nothing_back, fix);
}


// ---- typed tasks inside typed tasks ----

// A typed task that starts PARTS typed tasks of its own and returns the sum of their results. They
// live in its scratch, which is fine as it gets every one before it returns.
static uint32_t add_up_parts(void *ctx)
{
    const uint32_t *base = ctx;
    rc_arena *scratch = rc_task_scratch();
    rc_span_future_u32 parts = rc_span_future_u32_make(PARTS, scratch);
    uint32_t total = 0;

    for (uint32_t i = 0; i < parts.num; i++) {
        rc_span_future_u32_set(parts, i, rc_task_u32_run(triple, keep_u32(*base + i, scratch), scratch));
    }

    for (uint32_t i = 0; i < parts.num; i++) {
        total += rc_future_u32_get(rc_span_future_u32_get(parts, i));
    }

    return total;
}


static void check_typed_tasks_inside_typed_tasks(rc_arena *tasks)
{
    rc_span_future_u32 wholes = rc_span_future_u32_make(PARTS, tasks);
    rc_span_u32 totals = rc_span_u32_make(PARTS, tasks);

    for (uint32_t i = 0; i < wholes.num; i++) {
        rc_span_future_u32_set(wholes, i, rc_task_u32_run(add_up_parts, keep_u32(i * 100, tasks), tasks));
    }

    for (uint32_t i = 0; i < wholes.num; i++) {
        rc_span_u32_set(totals, i, rc_future_u32_get(rc_span_future_u32_get(wholes, i)));
    }

    // Each is 3 x (8 lots of the base, plus 0 + 1 + ... + 7)
    for (uint32_t i = 0; i < totals.num; i++) {
        RC_CHECK(rc_span_u32_get(totals, i), ==, 3 * (PARTS * i * 100 + 28));
    }
}


RC_TEST_STEP(future, a_typed_task_can_start_typed_tasks_and_get_their_results, fix)
{
    for_each_thread_count(check_typed_tasks_inside_typed_tasks, fix);
}


// ---- other threads ----

// A thread that is neither a worker nor the test's, getting a big result.
typedef struct getting_thread {
    rc_future_big_result f;
    big_result got;
} getting_thread;


static void get_on_a_thread(void *ctx)
{
    getting_thread *getting = ctx;

    getting->got = rc_future_big_result_get(getting->f);
}


static void check_a_result_read_on_another_thread(rc_arena *tasks)
{
    uint8_t seed = 0x33;
    getting_thread getting = {.f = rc_task_big_result_run(fill_big, &seed, tasks)};
    rc_thread thread = rc_thread_make(get_on_a_thread, &getting);
    bool started = rc_thread_is_valid(thread);

    if (started) {
        rc_thread_join(&thread);
    }

    // The task must have run before the frame holding its seed goes, whatever happened
    rc_future_wait(getting.f.any);
    RC_CHECK_TRUE(started);
    RC_CHECK_TRUE(is_filled_from(&getting.got, seed));
}


RC_TEST_THREADS(future, a_result_can_be_read_on_any_thread, fix)
{
    for_each_thread_count(check_a_result_read_on_another_thread, fix);
}


// ---- typed futures and parallel for ----

// A range of values, filled by a parallel for after a typed task that gives the first, and
// added up by a typed task after the parallel for.
typedef struct filled_range {
    rc_future_u32 first;
    rc_span_u32 values;
} filled_range;


static void fill_from_first(void *ctx, uint32_t begin, uint32_t end)
{
    const filled_range *range = ctx;
    uint32_t first = rc_future_u32_is_ready(range->first) ? rc_future_u32_get(range->first) : not_ready;

    for (uint32_t i = begin; i < end; i++) {
        rc_span_u32_set(range->values, i, first == not_ready ? not_ready : first + i);
    }
}


static uint32_t add_up_range(void *ctx)
{
    const filled_range *range = ctx;
    uint32_t total = 0;

    for (uint32_t i = 0; i < range->values.num; i++) {
        uint32_t value = rc_span_u32_get(range->values, i);

        if (value == not_ready) {
            return not_ready;
        }

        total += value;
    }

    return total;
}


static void check_typed_futures_around_a_parallel_for(rc_arena *tasks)
{
    filled_range range = {
        .first = rc_task_u32_run(triple, keep_u32(10, tasks), tasks),
        .values = rc_span_u32_make_zero(MANY, tasks)
    };
    rc_future filled = rc_task_parallel_for_after(fill_from_first, &range, MANY, 16, RC_FUTURES(range.first.any), tasks);
    uint32_t total = rc_future_u32_get(rc_task_u32_run_after(add_up_range, &range, filled, tasks));

    // 30 + 31 + ... + (30 + MANY - 1)
    RC_CHECK(total, ==, (uint32_t)(MANY * 30 + MANY * (MANY - 1) / 2));
}


RC_TEST_STEP(future, typed_tasks_can_come_before_and_after_a_parallel_for, fix)
{
    for_each_thread_count(check_typed_futures_around_a_parallel_for, fix);
}
