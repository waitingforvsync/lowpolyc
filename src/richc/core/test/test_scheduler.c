// test_scheduler.c
//
// Tests for the scheduler, its tasks and their futures. Many run once with no workers, where the
// test's own thread runs every task, and again with one worker and with several. Tasks never
// check anything themselves, as a failing check leaves the test from the test's own thread only:
// they record what they saw, and the test checks it once they have finished.
//
// wasm without threads cannot start workers or other threads, so only the runs without them
// happen there.

#include "richc/arena_ts.h"
#include "richc/array/u32.h"
#include "richc/array/u8.h"
#include "richc/test.h"
#include "richc/thread/mutex.h"
#include "richc/thread/scheduler.h"
#include "richc/thread/thread.h"
#include "richc/time.h"

#if defined(__wasm__) && !defined(__wasm_atomics__)
#  define RC_TEST_THREADS RC_TEST_STEP_SKIP
static const uint32_t thread_counts[] = {RC_SCHEDULER_NO_THREADS};
#else
#  define RC_TEST_THREADS RC_TEST_STEP
static const uint32_t thread_counts[] = {RC_SCHEDULER_NO_THREADS, 1, 3};
#endif

enum {
    MANY_TASKS = 1000,
    PARENTS = 8,
    CHILDREN = 100,
    DEEP_PARENTS = 500,
    DEEP_CHILDREN = 20,
    WAITERS = 4,
    SUBMITTERS = 4
};

// How long a test waits for something to happen by itself before calling it a failure.
static const uint64_t patience_ns = UINT64_C(5000000000);

// Whether a test has the scheduler set up, so the fixture can stop it if the test fails.
static bool scheduler_running;

// Lets gated tasks finish.
static rc_atomic_bool gate_open;

RC_TEST_GROUP_DATA(scheduler) {
    rc_arena arena;   // the scheduler's
    rc_arena tasks;   // for the tasks the test starts
};


RC_TEST_GROUP_INIT(scheduler, fix)
{
    *fix = (RC_TEST_GROUP_DATA(scheduler)) {
        .arena = rc_arena_make_default(),
        .tasks = rc_arena_make_default()
    };
}


// A test that fails can leave the scheduler running, and a gated task spinning in it.
RC_TEST_GROUP_DEINIT(scheduler, fix)
{
    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    if (scheduler_running) {
        rc_scheduler_deinit();
        scheduler_running = false;
    }

    rc_arena_release(&fix->tasks);
    rc_arena_release(&fix->arena);
}


// Set the scheduler up in arena with threads workers and a table of slots, checking every worker
// started, and shut the gate.
static void start_scheduler(rc_arena *arena, uint32_t threads, uint32_t slots)
{
    rc_scheduler_desc desc = {.threads = threads, .slots = slots};
    bool started = rc_scheduler_init(&desc, arena);

    scheduler_running = true;
    rc_atomic_bool_store(&gate_open, false, RC_MEMORY_ORDER_RELAXED);
    RC_CHECK_TRUE(started);
}


static void stop_scheduler(void)
{
    rc_scheduler_deinit();
    scheduler_running = false;
}


// Run check once for each number of workers, each time with a scheduler and arenas of its own.
static void for_each_thread_count(uint32_t slots, void (*check)(rc_arena *tasks), RC_TEST_GROUP_DATA(scheduler) *fix)
{
    for (uint32_t i = 0; i < RC_COUNT(thread_counts); i++) {
        start_scheduler(&fix->arena, thread_counts[i], slots);
        check(&fix->tasks);
        stop_scheduler();
        rc_arena_reset(&fix->arena);
        rc_arena_reset(&fix->tasks);
    }
}


// Whether f becomes ready within our patience, without this thread running anything.
static bool becomes_ready_by_itself(rc_future f)
{
    uint64_t start = rc_time_now_ns();

    while (!rc_future_is_ready(f)) {
        if (rc_time_now_ns() - start > patience_ns) {
            return false;
        }

        rc_thread_yield();
    }

    return true;
}


// ---- tasks for the tests ----

static void count_one(void *ctx)
{
    (void)rc_atomic_u32_fetch_add(ctx, 1, RC_MEMORY_ORDER_RELAXED);
}


static void wait_for_the_gate(void)
{
    while (!rc_atomic_bool_load(&gate_open, RC_MEMORY_ORDER_ACQUIRE)) {
        rc_thread_yield();
    }
}


// Count one once the gate opens.
static void count_one_once_open(void *ctx)
{
    wait_for_the_gate();
    count_one(ctx);
}


// A task that writes its number into a log, in the order the tasks run.
typedef struct log_entry {
    rc_span_u32 log;
    uint32_t *logged;
    uint32_t number;
} log_entry;


static void log_number(void *ctx)
{
    log_entry *entry = ctx;

    rc_span_u32_set(entry->log, *entry->logged, entry->number);
    (*entry->logged)++;
}


// Start a logging task for each of entries, numbered in order, all writing to log.
static rc_span_future start_logging(rc_span_u32 log, uint32_t *logged, log_entry *entries, uint32_t count, rc_arena *tasks)
{
    rc_span_future futures = rc_span_future_make(count, tasks);

    for (uint32_t i = 0; i < count; i++) {
        entries[i] = (log_entry) {.log = log, .logged = logged, .number = i};
        rc_span_future_set(futures, i, rc_task_run(log_number, &entries[i], tasks));
    }

    return futures;
}


// ---- setting up ----

RC_TEST_STEP(scheduler, init_and_deinit_again_and_again, fix)
{
    for (uint32_t round = 0; round < 3; round++) {
        for (uint32_t i = 0; i < RC_COUNT(thread_counts); i++) {
            start_scheduler(&fix->arena, thread_counts[i], 0);
            stop_scheduler();
            rc_arena_reset(&fix->arena);
        }
    }
}


// Start a task that only a worker could run, as this thread never runs tasks.
static void check_a_worker_runs_it(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future f = rc_task_run(count_one, &count, tasks);

    RC_CHECK_TRUE(becomes_ready_by_itself(f));
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


RC_TEST_STEP(scheduler, the_default_threads_start_and_run_tasks, fix)
{
    start_scheduler(&fix->arena, 0, 0);
    if (rc_thread_hardware_concurrency() > 1) {
        check_a_worker_runs_it(&fix->tasks);
    }

    stop_scheduler();
}


RC_TEST_STEP(scheduler, threads_that_cannot_start_say_so, fix)
{
    rc_scheduler_desc desc = {.threads = RC_THREAD_MAX + 1};
    bool started = rc_scheduler_init(&desc, &fix->arena);
    rc_atomic_u32 count = {0};

    // It runs with whatever it has, even no workers at all
    scheduler_running = true;
    rc_future_wait(rc_task_run(count_one, &count, &fix->tasks));
    stop_scheduler();
    RC_CHECK_FALSE(started);
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


// ---- running and waiting ----

static void check_wait_runs_the_task(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future f = rc_task_run(count_one, &count, tasks);

    rc_future_wait(f);
    RC_CHECK_TRUE(rc_future_is_ready(f));
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


RC_TEST_STEP(scheduler, wait_runs_the_task, fix)
{
    for_each_thread_count(0, check_wait_runs_the_task, fix);
}


RC_TEST(scheduler, the_zero_future_is_ready_without_a_scheduler)
{
    rc_future none = {0};

    RC_CHECK_TRUE(rc_future_is_ready(none));
    rc_future_wait(none);
}


RC_TEST_STEP(scheduler, the_zero_future_is_ready_with_one, fix)
{
    rc_future none = {0};

    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    RC_CHECK_TRUE(rc_future_is_ready(none));
    rc_future_wait(none);
    RC_CHECK_FALSE(rc_scheduler_help());
    stop_scheduler();
}


static void check_help_runs_the_task(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future f = rc_task_run(count_one, &count, tasks);

    RC_CHECK_FALSE(rc_future_is_ready(f));
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_TRUE(rc_future_is_ready(f));
    RC_CHECK_FALSE(rc_scheduler_help());
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


RC_TEST_STEP(scheduler, without_threads_a_task_waits_for_help, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    check_help_runs_the_task(&fix->tasks);
    stop_scheduler();
}


// Start a gated task, see it is pending, then open the gate and watch it finish without waiting
// for it.
static void check_a_worker_runs_it_once_open(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future f = rc_task_run(count_one_once_open, &count, tasks);

    RC_CHECK_FALSE(rc_future_is_ready(f));
    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    RC_CHECK_TRUE(becomes_ready_by_itself(f));
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


RC_TEST_THREADS(scheduler, a_worker_runs_a_task_nobody_waits_for, fix)
{
    start_scheduler(&fix->arena, 1, 0);

    // Give the worker time to find nothing to run and fall asleep, so the task has to wake it. If
    // it is slow to, the test still passes, but without trying the wake
    rc_thread_sleep_ns(10000000u);
    check_a_worker_runs_it_once_open(&fix->tasks);
    stop_scheduler();
}


// Wait for first, then start another counting task.
static rc_future wait_then_run(rc_future first, rc_atomic_u32 *count, rc_arena *tasks)
{
    rc_future_wait(first);
    return rc_task_run(count_one, count, tasks);
}


// Run a task to the end, then start another, which takes the slot the first left.
static void check_reuse_leaves_it_ready(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future first = rc_task_run(count_one, &count, tasks);
    rc_future second = wait_then_run(first, &count, tasks);

    RC_CHECK(second.index_, ==, first.index_);
    RC_CHECK_TRUE(rc_future_is_ready(first));
    RC_CHECK_FALSE(rc_future_is_ready(second));
    rc_future_wait(second);
}


RC_TEST_STEP(scheduler, a_future_stays_ready_once_its_slot_is_reused, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    check_reuse_leaves_it_ready(&fix->tasks);
    stop_scheduler();
}


// Start a scheduler with no workers and a table of slots, and a counting task that nothing has run
// yet.
static rc_future start_with_a_task(rc_atomic_u32 *count, uint32_t slots, RC_TEST_GROUP_DATA(scheduler) *fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, slots);
    return rc_task_run(count_one, count, &fix->tasks);
}


RC_TEST_STEP(scheduler, every_future_is_ready_after_deinit, fix)
{
    rc_atomic_u32 count = {0};
    rc_future f = start_with_a_task(&count, 0, fix);

    RC_CHECK_FALSE(rc_future_is_ready(f));
    stop_scheduler();
    RC_CHECK_TRUE(rc_future_is_ready(f));
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


// Start MANY_TASKS counting tasks on a big table and leave them to deinit, returning the futures.
static rc_span_future run_many_then_stop(rc_atomic_u32 *count, RC_TEST_GROUP_DATA(scheduler) *fix)
{
    rc_span_future futures = rc_span_future_make(MANY_TASKS, &fix->tasks);

    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, MANY_TASKS);
    for (uint32_t i = 0; i < futures.num; i++) {
        rc_span_future_set(futures, i, rc_task_run(count_one, count, &fix->tasks));
    }

    stop_scheduler();
    return futures;
}


// Whether every one of futures reads as ready.
static bool all_ready(rc_view_future futures)
{
    for (uint32_t i = 0; i < futures.num; i++) {
        if (!rc_future_is_ready(rc_view_future_get(futures, i))) {
            return false;
        }
    }

    return true;
}


RC_TEST_STEP(scheduler, futures_from_before_deinit_stay_ready_after_init, fix)
{
    rc_atomic_u32 count = {0};
    rc_span_future before = run_many_then_stop(&count, fix);
    rc_future after = start_with_a_task(&count, 1, fix);

    // Some of the old futures name slots the new table does not have, and one names the slot the
    // new task is pending in
    RC_CHECK(after.index_, ==, rc_span_future_get(before, 0).index_);
    RC_CHECK_FALSE(rc_future_is_ready(after));
    RC_CHECK_TRUE(all_ready(before.view));
    stop_scheduler();
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, (uint32_t)MANY_TASKS + 1);
}


RC_TEST_STEP(scheduler, help_runs_the_oldest_first, fix)
{
    log_entry entries[10] = {0};
    rc_span_u32 log = rc_span_u32_make_zero(RC_COUNT(entries), &fix->tasks);
    uint32_t logged = 0;

    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    (void)start_logging(log, &logged, entries, RC_COUNT(entries), &fix->tasks);
    while (rc_scheduler_help()) {
    }

    RC_CHECK(logged, ==, (uint32_t)RC_COUNT(entries));
    for (uint32_t i = 0; i < log.num; i++) {
        RC_CHECK(rc_span_u32_get(log, i), ==, i);
    }

    stop_scheduler();
}


// Start three logging tasks and wait for the middle one, which runs it alone, leaving the others to
// run in the order they came.
static void check_wait_takes_its_own(rc_arena *tasks)
{
    log_entry entries[3] = {0};
    rc_span_u32 log = rc_span_u32_make_zero(RC_COUNT(entries), tasks);
    uint32_t logged = 0;
    rc_span_future futures = start_logging(log, &logged, entries, RC_COUNT(entries), tasks);

    rc_future_wait(rc_span_future_get(futures, 1));
    RC_CHECK(logged, ==, 1u);
    RC_CHECK_FALSE(rc_future_is_ready(rc_span_future_get(futures, 0)));
    RC_CHECK_FALSE(rc_future_is_ready(rc_span_future_get(futures, 2)));
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_FALSE(rc_scheduler_help());
    RC_CHECK(rc_span_u32_get(log, 0), ==, 1u);
    RC_CHECK(rc_span_u32_get(log, 1), ==, 0u);
    RC_CHECK(rc_span_u32_get(log, 2), ==, 2u);
}


RC_TEST_STEP(scheduler, wait_runs_its_own_task_and_stops_there, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    check_wait_takes_its_own(&fix->tasks);
    stop_scheduler();
}


// Start MANY_TASKS counting tasks, keeping their futures, and wait for them all.
static void check_many_run(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_span_future futures = rc_span_future_make(MANY_TASKS, tasks);

    for (uint32_t i = 0; i < futures.num; i++) {
        rc_span_future_set(futures, i, rc_task_run(count_one, &count, tasks));
    }

    for (uint32_t i = 0; i < futures.num; i++) {
        rc_future_wait(rc_span_future_get(futures, i));
    }

    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, (uint32_t)MANY_TASKS);
}


RC_TEST_STEP(scheduler, the_table_grows_past_its_slots, fix)
{
    for_each_thread_count(1, check_many_run, fix);
    for_each_thread_count(17, check_many_run, fix);
}


RC_TEST_STEP(scheduler, deinit_finishes_every_task, fix)
{
    for (uint32_t i = 0; i < RC_COUNT(thread_counts); i++) {
        rc_atomic_u32 count = {0};

        start_scheduler(&fix->arena, thread_counts[i], 1);
        for (uint32_t j = 0; j < MANY_TASKS; j++) {
            (void)rc_task_run(count_one, &count, &fix->tasks);
        }

        stop_scheduler();
        rc_arena_reset(&fix->arena);
        RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, (uint32_t)MANY_TASKS);
    }
}


RC_TEST_STEP(scheduler, starting_a_task_runs_nothing_even_under_a_lock_it_takes, fix)
{
    rc_mutex lock = {0};
    rc_atomic_u32 count = {0};

    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    rc_mutex_lock(&lock);
    (void)rc_task_run(count_one, &count, &fix->tasks);
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 0u);
    rc_mutex_unlock(&lock);
    stop_scheduler();
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


// ---- tasks inside tasks ----

// A task that starts another and waits for it, recording whether it had run by then.
typedef struct outer_task {
    rc_arena arena;
    rc_atomic_u32 inner_count;
    uint32_t inner_count_after_wait;
} outer_task;


static void wait_for_inner(void *ctx)
{
    outer_task *outer = ctx;

    rc_future_wait(rc_task_run(count_one, &outer->inner_count, &outer->arena));
    outer->inner_count_after_wait = rc_atomic_u32_load(&outer->inner_count, RC_MEMORY_ORDER_RELAXED);
}


static void check_a_task_waits_for_its_own(rc_arena *tasks)
{
    outer_task outer = {.arena = rc_arena_make_default()};

    rc_future_wait(rc_task_run(wait_for_inner, &outer, tasks));
    rc_arena_release(&outer.arena);
    RC_CHECK(outer.inner_count_after_wait, ==, 1u);
}


RC_TEST_STEP(scheduler, a_task_can_wait_for_a_task_it_starts, fix)
{
    for_each_thread_count(0, check_a_task_waits_for_its_own, fix);
}


// Tasks that each start children through an arena they share, and perhaps wait for them. depth
// counts how deep parents are stacked on the thread running them, and deepest the most it reached.
typedef struct parent_task {
    rc_arena_ts *shared;
    rc_atomic_u32 *count;
    rc_atomic_u32 *deepest;
    uint32_t children;
} parent_task;

static RC_THREAD_LOCAL uint32_t parent_depth;


// Start the parent's children, keeping their futures in scratch.
static rc_span_future start_children(const parent_task *parent)
{
    rc_span_future children = rc_span_future_make(parent->children, rc_task_scratch());

    for (uint32_t i = 0; i < children.num; i++) {
        rc_arena *arena = rc_arena_ts_lock(parent->shared);

        rc_span_future_set(children, i, rc_task_run(count_one, parent->count, arena));
        rc_arena_ts_unlock(parent->shared);
    }

    return children;
}


// Record how deep this parent is stacked, if that is the deepest yet.
static void note_depth(rc_atomic_u32 *deepest)
{
    uint32_t seen = rc_atomic_u32_load(deepest, RC_MEMORY_ORDER_RELAXED);

    while (seen < parent_depth) {
        seen = rc_atomic_u32_compare_exchange(deepest, seen, parent_depth, RC_MEMORY_ORDER_RELAXED);
    }
}


static void start_and_wait_for_children(void *ctx)
{
    const parent_task *parent = ctx;
    rc_span_future children = start_children(parent);

    parent_depth++;
    note_depth(parent->deepest);
    for (uint32_t i = 0; i < children.num; i++) {
        rc_future_wait(rc_span_future_get(children, i));
    }

    parent_depth--;
}


static void start_children_and_go(void *ctx)
{
    (void)start_children(ctx);
}


// Start parents tasks running fn, wait for them all, and return how many children ran.
static uint32_t run_parents(rc_task_fn *fn, parent_task parent, uint32_t parents, rc_arena *tasks)
{
    rc_span_future futures = rc_span_future_make(parents, tasks);

    for (uint32_t i = 0; i < futures.num; i++) {
        rc_span_future_set(futures, i, rc_task_run(fn, &parent, tasks));
    }

    for (uint32_t i = 0; i < futures.num; i++) {
        rc_future_wait(rc_span_future_get(futures, i));
    }

    return rc_atomic_u32_load(parent.count, RC_MEMORY_ORDER_RELAXED);
}


static void check_tasks_wait_for_their_own(rc_arena *tasks)
{
    rc_arena_ts shared = rc_arena_ts_make_default();
    rc_atomic_u32 count = {0};
    rc_atomic_u32 deepest = {0};
    parent_task parent = {.shared = &shared, .count = &count, .deepest = &deepest, .children = CHILDREN};
    uint32_t children = run_parents(start_and_wait_for_children, parent, PARENTS, tasks);

    rc_arena_ts_release(&shared);
    RC_CHECK(children, ==, (uint32_t)(PARENTS * CHILDREN));
}


RC_TEST_STEP(scheduler, tasks_can_start_tasks_and_wait_for_them, fix)
{
    for_each_thread_count(0, check_tasks_wait_for_their_own, fix);
}


// Many parents waiting for their own children, each of whom a waiting parent should run itself
// rather than stack another parent on top. A wait that ran the oldest task stacked them all, which
// overflowed a worker's stack. With workers, a child another thread took leaves its parent free to
// take a newer parent, so a few stack up by chance, but never more as there are more parents.
static void check_waits_stay_shallow(rc_arena *tasks)
{
    rc_arena_ts shared = rc_arena_ts_make_default();
    rc_atomic_u32 count = {0};
    rc_atomic_u32 deepest = {0};
    parent_task parent = {.shared = &shared, .count = &count, .deepest = &deepest, .children = DEEP_CHILDREN};
    uint32_t children = run_parents(start_and_wait_for_children, parent, DEEP_PARENTS, tasks);

    rc_arena_ts_release(&shared);
    RC_CHECK(children, ==, (uint32_t)(DEEP_PARENTS * DEEP_CHILDREN));
    RC_CHECK(rc_atomic_u32_load(&deepest, RC_MEMORY_ORDER_RELAXED), <, 64u);
}


RC_TEST_STEP(scheduler, waiting_for_children_does_not_stack_parents, fix)
{
    for_each_thread_count(0, check_waits_stay_shallow, fix);
}


// Parents that start children and leave without waiting, so deinit has tasks still to find.
static void check_deinit_finishes_their_children(RC_TEST_GROUP_DATA(scheduler) *fix, uint32_t threads)
{
    rc_arena_ts shared = rc_arena_ts_make_default();
    rc_atomic_u32 count = {0};
    rc_atomic_u32 deepest = {0};
    parent_task parent = {.shared = &shared, .count = &count, .deepest = &deepest, .children = CHILDREN};

    start_scheduler(&fix->arena, threads, 0);
    for (uint32_t i = 0; i < PARENTS; i++) {
        (void)rc_task_run(start_children_and_go, &parent, &fix->tasks);
    }

    stop_scheduler();
    rc_arena_ts_release(&shared);
    rc_arena_reset(&fix->arena);
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, (uint32_t)(PARENTS * CHILDREN));
}


RC_TEST_STEP(scheduler, deinit_finishes_tasks_that_tasks_started, fix)
{
    for (uint32_t i = 0; i < RC_COUNT(thread_counts); i++) {
        check_deinit_finishes_their_children(fix, thread_counts[i]);
    }
}


// A task that helps, recording whether it found something to run.
typedef struct helping_task {
    bool helped;
    bool helped_again;
} helping_task;


static void help_twice(void *ctx)
{
    helping_task *helping = ctx;

    helping->helped = rc_scheduler_help();
    helping->helped_again = rc_scheduler_help();
}


RC_TEST_STEP(scheduler, a_task_can_help, fix)
{
    helping_task helping = {0};
    rc_atomic_u32 count = {0};

    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    (void)rc_task_run(count_one, &count, &fix->tasks);
    rc_future_wait(rc_task_run(help_twice, &helping, &fix->tasks));
    stop_scheduler();
    RC_CHECK_TRUE(helping.helped);
    RC_CHECK_FALSE(helping.helped_again);
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


// A gated task that says when it has started.
static rc_atomic_bool gated_started;


static void say_started_then_wait_for_the_gate(void *ctx)
{
    (void)ctx;
    rc_atomic_bool_store(&gated_started, true, RC_MEMORY_ORDER_RELEASE);
    wait_for_the_gate();
}


// Whether gated_started comes true within our patience.
static bool gated_task_starts(void)
{
    uint64_t start = rc_time_now_ns();

    while (!rc_atomic_bool_load(&gated_started, RC_MEMORY_ORDER_ACQUIRE)) {
        if (rc_time_now_ns() - start > patience_ns) {
            return false;
        }

        rc_thread_yield();
    }

    return true;
}


// Start a gated task, and once the worker has it, see there is nothing left to help with.
static void check_nothing_to_help_with(rc_arena *tasks)
{
    rc_future f = rc_task_run(say_started_then_wait_for_the_gate, NULL, tasks);

    RC_CHECK_TRUE(gated_task_starts());
    RC_CHECK_FALSE(rc_scheduler_help());
    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    rc_future_wait(f);
}


RC_TEST_THREADS(scheduler, help_finds_nothing_while_the_only_task_runs_elsewhere, fix)
{
    rc_atomic_bool_store(&gated_started, false, RC_MEMORY_ORDER_RELAXED);
    start_scheduler(&fix->arena, 1, 0);
    check_nothing_to_help_with(&fix->tasks);
    stop_scheduler();
}


// ---- other threads ----

// Threads other than the workers, each waiting for the same task.
typedef struct waiting_thread {
    rc_future f;
    rc_atomic_u32 *finished;
    bool saw_it_ready;
} waiting_thread;


static void wait_on_a_thread(void *ctx)
{
    waiting_thread *waiting = ctx;

    rc_future_wait(waiting->f);
    waiting->saw_it_ready = rc_future_is_ready(waiting->f);
    (void)rc_atomic_u32_fetch_add(waiting->finished, 1, RC_MEMORY_ORDER_RELEASE);
}


// Whether count reaches target within our patience.
static bool count_reaches(rc_atomic_u32 *count, uint32_t target)
{
    uint64_t start = rc_time_now_ns();

    while (rc_atomic_u32_load(count, RC_MEMORY_ORDER_ACQUIRE) < target) {
        if (rc_time_now_ns() - start > patience_ns) {
            return false;
        }

        rc_thread_yield();
    }

    return true;
}


// Start the threads, open the gate once they have had time to fall asleep, and wait for them to
// finish, failing rather than hanging if they never do.
static void wait_on_threads(waiting_thread *waits, rc_thread *threads, rc_atomic_u32 *finished)
{
    for (uint32_t i = 0; i < WAITERS; i++) {
        threads[i] = rc_thread_make(wait_on_a_thread, &waits[i]);
        RC_CHECK_TRUE(rc_thread_is_valid(threads[i]));
    }

    // If they are slow to fall asleep, the test still passes, but without trying the wake
    rc_thread_sleep_ns(10000000u);
    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    RC_CHECK_TRUE(count_reaches(finished, WAITERS));
    for (uint32_t i = 0; i < WAITERS; i++) {
        rc_thread_join(&threads[i]);
    }
}


// Start a gated task and threads that all wait for it, then open the gate.
static void check_every_waiter_wakes(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_atomic_u32 finished = {0};
    rc_future f = rc_task_run(count_one_once_open, &count, tasks);
    waiting_thread waits[WAITERS] = {
        {.f = f, .finished = &finished},
        {.f = f, .finished = &finished},
        {.f = f, .finished = &finished},
        {.f = f, .finished = &finished}
    };
    rc_thread threads[WAITERS] = {0};

    wait_on_threads(waits, threads, &finished);
    for (uint32_t i = 0; i < WAITERS; i++) {
        RC_CHECK_TRUE(waits[i].saw_it_ready);
    }
}


RC_TEST_THREADS(scheduler, every_thread_waiting_for_a_task_wakes, fix)
{
    start_scheduler(&fix->arena, 1, 0);
    check_every_waiter_wakes(&fix->tasks);
    stop_scheduler();
}


// A thread that is not a worker, starting tasks through an arena of its own.
typedef struct submitting_thread {
    rc_arena arena;
    rc_atomic_u32 *count;
} submitting_thread;


static void submit_many(void *ctx)
{
    submitting_thread *submitting = ctx;

    for (uint32_t i = 0; i < MANY_TASKS; i++) {
        (void)rc_task_run(count_one, submitting->count, &submitting->arena);
    }
}


// Have SUBMITTERS threads start counting tasks at once while this one helps, then join them.
static void start_tasks_on_threads(rc_atomic_u32 *count)
{
    submitting_thread submitters[SUBMITTERS] = {0};
    rc_thread threads[SUBMITTERS] = {0};

    for (uint32_t i = 0; i < SUBMITTERS; i++) {
        submitters[i] = (submitting_thread) {.arena = rc_arena_make_default(), .count = count};
        threads[i] = rc_thread_make(submit_many, &submitters[i]);
    }

    while (rc_scheduler_help()) {
    }

    for (uint32_t i = 0; i < SUBMITTERS; i++) {
        RC_CHECK_TRUE(rc_thread_is_valid(threads[i]));
        rc_thread_join(&threads[i]);
    }

    // Every submitter has finished starting, so deinit, run by the caller, will find the rest
    for (uint32_t i = 0; i < SUBMITTERS; i++) {
        rc_arena_release(&submitters[i].arena);
    }
}


RC_TEST_THREADS(scheduler, threads_can_start_tasks_at_once, fix)
{
    for (uint32_t i = 0; i < RC_COUNT(thread_counts); i++) {
        rc_atomic_u32 count = {0};

        start_scheduler(&fix->arena, thread_counts[i], 1);
        start_tasks_on_threads(&count);
        stop_scheduler();
        rc_arena_reset(&fix->arena);
        RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, (uint32_t)(SUBMITTERS * MANY_TASKS));
    }
}


// ---- scratch ----

// Where a task's first scratch allocation landed.
static void record_scratch(void *ctx)
{
    uint8_t **where = ctx;

    *where = rc_arena_alloc(rc_task_scratch(), 64);
}


RC_TEST_STEP(scheduler, scratch_goes_back_after_each_task, fix)
{
    uint8_t *first = NULL;
    uint8_t *second = NULL;

    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    rc_future_wait(rc_task_run(record_scratch, &first, &fix->tasks));
    rc_future_wait(rc_task_run(record_scratch, &second, &fix->tasks));
    stop_scheduler();
    RC_CHECK_TRUE(first != NULL);
    RC_CHECK_TRUE(first == second);
}


// Have the worker run record_scratch into where, with this thread never running it.
static bool worker_records_scratch(uint8_t **where, rc_arena *tasks)
{
    return becomes_ready_by_itself(rc_task_run(record_scratch, where, tasks));
}


RC_TEST_THREADS(scheduler, a_workers_scratch_goes_back_after_each_task, fix)
{
    uint8_t *first = NULL;
    uint8_t *second = NULL;

    start_scheduler(&fix->arena, 1, 0);
    RC_CHECK_TRUE(worker_records_scratch(&first, &fix->tasks));
    RC_CHECK_TRUE(worker_records_scratch(&second, &fix->tasks));
    stop_scheduler();
    RC_CHECK_TRUE(first != NULL);
    RC_CHECK_TRUE(first == second);
}


// A task that fills some scratch, then waits for one that takes scratch of its own, which on the
// same thread must come after it and leave it be, and go back once it returns.
typedef struct scratch_nest {
    rc_arena arena;
    uint8_t *outer;
    uint8_t *inner;
    uint8_t *after_inner;
    bool outer_kept;
} scratch_nest;


// Whether every byte of bytes is value.
static bool all_bytes(rc_span_u8 bytes, uint8_t value)
{
    for (uint32_t i = 0; i < bytes.num; i++) {
        if (rc_span_u8_get(bytes, i) != value) {
            return false;
        }
    }

    return true;
}


static void fill_scratch_and_wait(void *ctx)
{
    scratch_nest *nest = ctx;
    rc_span_u8 outer = rc_span_u8_make(64, rc_task_scratch());

    for (uint32_t i = 0; i < outer.num; i++) {
        rc_span_u8_set(outer, i, 0xA5);
    }

    rc_future_wait(rc_task_run(record_scratch, &nest->inner, &nest->arena));
    nest->outer = outer.data;
    nest->after_inner = rc_arena_alloc(rc_task_scratch(), 64);
    nest->outer_kept = all_bytes(outer, 0xA5);
}


RC_TEST_STEP(scheduler, scratch_nests_when_a_task_runs_inside_another, fix)
{
    scratch_nest nest = {.arena = rc_arena_make_default()};
    uint8_t *after = NULL;

    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    rc_future_wait(rc_task_run(fill_scratch_and_wait, &nest, &fix->tasks));
    rc_future_wait(rc_task_run(record_scratch, &after, &fix->tasks));
    stop_scheduler();
    rc_arena_release(&nest.arena);
    RC_CHECK_TRUE(nest.inner != nest.outer);
    RC_CHECK_TRUE(nest.after_inner == nest.inner);
    RC_CHECK_TRUE(nest.outer_kept);
    RC_CHECK_TRUE(after == nest.outer);
}


// A thread that is not a worker, waiting for a task that records its scratch and holds it until
// the gate opens.
typedef struct scratch_holder {
    rc_arena arena;
    rc_atomic_u32 *holding;
    uint8_t *scratch;
} scratch_holder;


static void hold_scratch(void *ctx)
{
    scratch_holder *holder = ctx;

    holder->scratch = rc_arena_alloc(rc_task_scratch(), 64);
    (void)rc_atomic_u32_fetch_add(holder->holding, 1, RC_MEMORY_ORDER_RELEASE);
    wait_for_the_gate();
}


static void run_holding_scratch(void *ctx)
{
    scratch_holder *holder = ctx;

    rc_future_wait(rc_task_run(hold_scratch, holder, &holder->arena));
}


// Two threads run scratch-holding tasks at once, which must not share an arena.
static void check_helpers_have_scratch_of_their_own(void)
{
    rc_atomic_u32 holding = {0};
    scratch_holder holders[2] = {
        {.arena = rc_arena_make_default(), .holding = &holding},
        {.arena = rc_arena_make_default(), .holding = &holding}
    };
    rc_thread first = rc_thread_make(run_holding_scratch, &holders[0]);
    rc_thread second = rc_thread_make(run_holding_scratch, &holders[1]);
    bool both_held = count_reaches(&holding, 2);

    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    rc_thread_join(&first);
    rc_thread_join(&second);
    rc_arena_release(&holders[0].arena);
    rc_arena_release(&holders[1].arena);
    RC_CHECK_TRUE(both_held);
    RC_CHECK_TRUE(holders[0].scratch != holders[1].scratch);
}


RC_TEST_THREADS(scheduler, threads_that_help_have_scratch_of_their_own, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    check_helpers_have_scratch_of_their_own();
    stop_scheduler();
}
