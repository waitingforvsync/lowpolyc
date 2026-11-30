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
#include "richc/thread/scheduler.h"
#include "richc/thread/spinlock.h"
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


// Gated tasks that count themselves in as they begin running.
static void count_in_then_wait_for_the_gate(void *ctx)
{
    (void)rc_atomic_u32_fetch_add(ctx, 1, RC_MEMORY_ORDER_RELEASE);
    wait_for_the_gate();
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


// Start a scheduler with no workers and a table of slots, and a counting task nothing has run yet.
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


// Record value in most, if it is the most yet.
static void note_most(rc_atomic_u32 *most, uint32_t value)
{
    uint32_t seen = rc_atomic_u32_load(most, RC_MEMORY_ORDER_RELAXED);

    while (seen < value) {
        seen = rc_atomic_u32_compare_exchange(most, seen, value, RC_MEMORY_ORDER_RELAXED);
    }
}


static void start_and_wait_for_children(void *ctx)
{
    const parent_task *parent = ctx;
    rc_span_future children = start_children(parent);

    parent_depth++;
    note_most(parent->deepest, parent_depth);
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


// Start a gated task, and once the worker is running it, see there is nothing left to help with.
static void check_nothing_to_help_with(rc_arena *tasks)
{
    rc_atomic_u32 running = {0};
    rc_future f = rc_task_run(count_in_then_wait_for_the_gate, &running, tasks);

    RC_CHECK_TRUE(count_reaches(&running, 1));
    RC_CHECK_FALSE(rc_scheduler_help());
    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    rc_future_wait(f);
}


RC_TEST_THREADS(scheduler, help_finds_nothing_while_the_only_task_runs_elsewhere, fix)
{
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


// Start the threads, open the gate once they have had time to fall asleep, and wait for them to
// finish, failing rather than hanging if they never do. A thread that never finishes cannot be
// joined, so that is checked first, and the rest only once every thread that started is joined.
static void wait_on_threads(waiting_thread *waits, rc_thread *threads, rc_atomic_u32 *finished)
{
    uint32_t started = 0;

    for (uint32_t i = 0; i < WAITERS; i++) {
        threads[i] = rc_thread_make(wait_on_a_thread, &waits[i]);
        started += rc_thread_is_valid(threads[i]) ? 1u : 0u;
    }

    // If they are slow to fall asleep, the test still passes, but without trying the wake
    rc_thread_sleep_ns(10000000u);
    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    RC_CHECK_TRUE(count_reaches(finished, started));
    for (uint32_t i = 0; i < WAITERS; i++) {
        if (rc_thread_is_valid(threads[i])) {
            rc_thread_join(&threads[i]);
        }
    }

    RC_CHECK(started, ==, (uint32_t)WAITERS);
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


// A thread that is not a worker, starting counting tasks through an arena of its own, perhaps after
// first, and counting itself in head_started once it has started a few.
typedef struct submitting_thread {
    rc_arena arena;
    rc_future first;
    rc_atomic_u32 *count;
    rc_atomic_u32 *head_started;
} submitting_thread;


static void submit_many(void *ctx)
{
    submitting_thread *submitting = ctx;

    for (uint32_t i = 0; i < MANY_TASKS; i++) {
        (void)rc_task_run(count_one, submitting->count, &submitting->arena);
    }
}


// Help until nothing is ready to run, then join every one of threads that started, returning how
// many did.
static uint32_t help_then_join(rc_thread threads[SUBMITTERS])
{
    uint32_t started = 0;

    while (rc_scheduler_help()) {
    }

    for (uint32_t i = 0; i < SUBMITTERS; i++) {
        if (rc_thread_is_valid(threads[i])) {
            rc_thread_join(&threads[i]);
            started++;
        }
    }

    return started;
}


// Stop the scheduler, which sees the submitters' tasks through, then release their arenas.
static uint32_t stop_then_release(submitting_thread submitters[SUBMITTERS], uint32_t started)
{
    stop_scheduler();
    for (uint32_t i = 0; i < SUBMITTERS; i++) {
        rc_arena_release(&submitters[i].arena);
    }

    return started;
}


// Set the scheduler up in arena with threads workers, have SUBMITTERS threads run submit at once
// while this one helps, then join them and stop it, returning how many threads started.
static uint32_t run_submitters(rc_arena *arena, uint32_t threads, void (*submit)(void *ctx), rc_atomic_u32 *count)
{
    submitting_thread submitters[SUBMITTERS] = {0};
    rc_thread submitting[SUBMITTERS] = {0};

    start_scheduler(arena, threads, 1);
    for (uint32_t i = 0; i < SUBMITTERS; i++) {
        submitters[i] = (submitting_thread) {.arena = rc_arena_make_default(), .count = count};
        submitting[i] = rc_thread_make(submit, &submitters[i]);
    }

    return stop_then_release(submitters, help_then_join(submitting));
}


RC_TEST_THREADS(scheduler, threads_can_start_tasks_at_once, fix)
{
    for (uint32_t i = 0; i < RC_COUNT(thread_counts); i++) {
        rc_atomic_u32 count = {0};
        uint32_t started = run_submitters(&fix->arena, thread_counts[i], submit_many, &count);

        rc_arena_reset(&fix->arena);
        RC_CHECK(started, ==, (uint32_t)SUBMITTERS);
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


// ---- tasks after tasks ----

enum {
    CHAIN = 100,
    LONG_CHAIN = 10000,
    COPIES = 40,
    RACE_ROUNDS = 20,
    PAIR_ROUNDS = 8,
    RACE_TASKS = 250,
    RACE_HEAD_START = 50
};


// Whether f finishes within our patience, helping meanwhile but never sleeping, so a task that is
// never ready to run fails the test rather than hanging it.
static bool finishes(rc_future f)
{
    uint64_t start = rc_time_now_ns();

    while (!rc_future_is_ready(f)) {
        if (rc_time_now_ns() - start > patience_ns) {
            return false;
        }

        if (!rc_scheduler_help()) {
            rc_thread_yield();
        }
    }

    return true;
}


// A task that records, when it runs, whether the tasks it came after had all finished, and how
// many times it ran. It also waits for each of them, which must return at once.
typedef struct after_check {
    rc_view_future before;
    uint32_t runs;
    bool all_ready_when_run;
} after_check;


static void check_before_ran(void *ctx)
{
    after_check *check = ctx;

    check->all_ready_when_run = all_ready(check->before);
    for (uint32_t i = 0; i < check->before.num; i++) {
        rc_future_wait(rc_view_future_get(check->before, i));
    }

    check->runs++;
}


// How many futures RC_FUTURES has made, to see it works each out once.
static uint32_t futures_made;


static rc_future make_future(uint32_t index)
{
    futures_made++;
    return (rc_future) {.gen_ = 1, .index_ = index};
}


RC_TEST(scheduler, rc_futures_lists_what_it_is_given)
{
    rc_future x = {.gen_ = 1, .index_ = 10};
    rc_view_future one = RC_FUTURES(x);
    rc_view_future mixed = RC_FUTURES(make_future(20), (rc_future) {.gen_ = 3, .index_ = 30}, {0}, x);

    RC_CHECK(one.num, ==, 1u);
    RC_CHECK(rc_view_future_get(one, 0).gen_, ==, (uint64_t)1);
    RC_CHECK(rc_view_future_get(one, 0).index_, ==, 10u);
    RC_CHECK(mixed.num, ==, 4u);
    RC_CHECK(futures_made, ==, 1u);
    RC_CHECK(rc_view_future_get(mixed, 0).index_, ==, 20u);
    RC_CHECK(rc_view_future_get(mixed, 1).gen_, ==, (uint64_t)3);
    RC_CHECK(rc_view_future_get(mixed, 2).gen_, ==, (uint64_t)0);
    RC_CHECK(rc_view_future_get(mixed, 3).index_, ==, 10u);
}


// Start CHAIN logging tasks, each after the one before, and see them run in order.
static void check_a_chain_runs_in_order(rc_arena *tasks)
{
    log_entry entries[CHAIN] = {0};
    rc_span_u32 log = rc_span_u32_make_zero(CHAIN, tasks);
    uint32_t logged = 0;
    rc_future last = {0};

    for (uint32_t i = 0; i < CHAIN; i++) {
        entries[i] = (log_entry) {.log = log, .logged = &logged, .number = i};
        last = rc_task_run_after(log_number, &entries[i], last, tasks);
    }

    RC_CHECK_TRUE(finishes(last));
    RC_CHECK(logged, ==, (uint32_t)CHAIN);
    for (uint32_t i = 0; i < log.num; i++) {
        RC_CHECK(rc_span_u32_get(log, i), ==, i);
    }
}


RC_TEST_STEP(scheduler, a_chain_runs_in_order, fix)
{
    for_each_thread_count(0, check_a_chain_runs_in_order, fix);
}


// A counting task in a chain, noting how deep it is stacked on its thread.
typedef struct chain_task {
    rc_atomic_u32 *count;
    rc_atomic_u32 *deepest;
} chain_task;

static RC_THREAD_LOCAL uint32_t chain_depth;


static void count_one_noting_depth(void *ctx)
{
    const chain_task *task = ctx;

    chain_depth++;
    note_most(task->deepest, chain_depth);
    count_one(task->count);
    chain_depth--;
}


// A chain of LONG_CHAIN tasks, each of which, finishing, makes the next ready to run rather than
// running it then and there, so none is ever stacked on another.
static void check_a_long_chain_stays_flat(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_atomic_u32 deepest = {0};
    chain_task task = {.count = &count, .deepest = &deepest};
    rc_future last = {0};

    for (uint32_t i = 0; i < LONG_CHAIN; i++) {
        last = rc_task_run_after(count_one_noting_depth, &task, last, tasks);
    }

    RC_CHECK_TRUE(finishes(last));
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, (uint32_t)LONG_CHAIN);
    RC_CHECK(rc_atomic_u32_load(&deepest, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


RC_TEST_STEP(scheduler, a_long_chain_stays_flat, fix)
{
    for_each_thread_count(0, check_a_long_chain_stays_flat, fix);
}


// A, then B and C after A, then D after B and C.
static void check_a_diamond(rc_arena *tasks)
{
    after_check a = {0};
    rc_future fa = rc_task_run(check_before_ran, &a, tasks);
    after_check b = {.before = RC_FUTURES(fa)};
    after_check c = {.before = RC_FUTURES(fa)};
    rc_future fb = rc_task_run_after(check_before_ran, &b, fa, tasks);
    rc_future fc = rc_task_run_after(check_before_ran, &c, fa, tasks);
    after_check d = {.before = RC_FUTURES(fa, fb, fc)};
    rc_future fd = rc_task_run_after_multiple(check_before_ran, &d, RC_FUTURES(fb, fc), tasks);

    RC_CHECK_TRUE(finishes(fd));
    RC_CHECK(a.runs, ==, 1u);
    RC_CHECK(b.runs, ==, 1u);
    RC_CHECK(c.runs, ==, 1u);
    RC_CHECK(d.runs, ==, 1u);
    RC_CHECK_TRUE(b.all_ready_when_run);
    RC_CHECK_TRUE(c.all_ready_when_run);
    RC_CHECK_TRUE(d.all_ready_when_run);
}


RC_TEST_STEP(scheduler, a_diamond_runs_in_order, fix)
{
    for_each_thread_count(0, check_a_diamond, fix);
}


// A to E at once, then F after A, B and C, and G after D and E.
static void check_two_joins(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future a = rc_task_run(count_one, &count, tasks);
    rc_future b = rc_task_run(count_one, &count, tasks);
    rc_future c = rc_task_run(count_one, &count, tasks);
    rc_future d = rc_task_run(count_one, &count, tasks);
    rc_future e = rc_task_run(count_one, &count, tasks);
    after_check f = {.before = RC_FUTURES(a, b, c)};
    after_check g = {.before = RC_FUTURES(d, e)};
    rc_future ff = rc_task_run_after_multiple(check_before_ran, &f, f.before, tasks);
    rc_future fg = rc_task_run_after_multiple(check_before_ran, &g, g.before, tasks);

    RC_CHECK_TRUE(finishes(ff));
    RC_CHECK_TRUE(finishes(fg));
    RC_CHECK(f.runs, ==, 1u);
    RC_CHECK(g.runs, ==, 1u);
    RC_CHECK_TRUE(f.all_ready_when_run);
    RC_CHECK_TRUE(g.all_ready_when_run);
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 5u);
}


RC_TEST_STEP(scheduler, two_joins_from_one_set_of_tasks, fix)
{
    for_each_thread_count(0, check_two_joins, fix);
}


// Start A and B after it, see B wait for A, then run them by helping.
static void check_b_waits_for_a(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future a = rc_task_run(count_one, &count, tasks);
    rc_future b = rc_task_run_after(count_one, &count, a, tasks);

    RC_CHECK_FALSE(rc_future_is_ready(b));
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_TRUE(rc_future_is_ready(a));
    RC_CHECK_FALSE(rc_future_is_ready(b));
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_TRUE(rc_future_is_ready(b));
    RC_CHECK_FALSE(rc_scheduler_help());
}


RC_TEST_STEP(scheduler, a_task_waits_to_run_until_what_it_came_after_has, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    check_b_waits_for_a(&fix->tasks);
    stop_scheduler();
}


// A counting task that has run already.
static rc_future finished_task(rc_atomic_u32 *count, rc_arena *tasks)
{
    rc_future f = rc_task_run(count_one, count, tasks);

    rc_future_wait(f);
    return f;
}


// A task after a list mixing a finished task, two pending ones, one of them twice, and {0}, which
// must wait for exactly the pending ones.
static void check_a_mixed_list(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future done = finished_task(&count, tasks);
    rc_future first = rc_task_run(count_one, &count, tasks);
    rc_future second = rc_task_run(count_one, &count, tasks);
    after_check check = {.before = RC_FUTURES(first, second)};
    rc_future last = rc_task_run_after_multiple(check_before_ran, &check, RC_FUTURES(done, first, {0}, second, first), tasks);

    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_FALSE(rc_future_is_ready(last));
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_FALSE(rc_future_is_ready(last));
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_TRUE(rc_future_is_ready(last));
    RC_CHECK_FALSE(rc_scheduler_help());
    RC_CHECK(check.runs, ==, 1u);
    RC_CHECK_TRUE(check.all_ready_when_run);
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 3u);
}


RC_TEST_STEP(scheduler, a_task_waits_for_exactly_the_pending_ones_in_its_list, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    check_a_mixed_list(&fix->tasks);
    stop_scheduler();
}


// Start a task after first, which has finished, and see it can run at once.
static bool ready_to_run_at_once_after(rc_view_future first, rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future after = rc_task_run_after_multiple(count_one, &count, first, tasks);

    return rc_scheduler_help() && rc_future_is_ready(after);
}


static void check_finished_futures_hold_nothing_back(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future done = finished_task(&count, tasks);
    rc_future none = {0};

    RC_CHECK_TRUE(ready_to_run_at_once_after(RC_FUTURES(done), tasks));
    RC_CHECK_TRUE(ready_to_run_at_once_after(RC_FUTURES(none), tasks));
    RC_CHECK_TRUE(ready_to_run_at_once_after((rc_view_future) {0}, tasks));
    RC_CHECK_TRUE(ready_to_run_at_once_after(RC_FUTURES(done, none, done), tasks));
}


RC_TEST_STEP(scheduler, finished_and_zero_futures_hold_nothing_back, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    check_finished_futures_hold_nothing_back(&fix->tasks);
    stop_scheduler();
}


RC_TEST_STEP(scheduler, futures_from_before_deinit_hold_nothing_back, fix)
{
    rc_atomic_u32 count = {0};
    rc_span_future before = run_many_then_stop(&count, fix);

    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 1);
    RC_CHECK_TRUE(ready_to_run_at_once_after(before.view, &fix->tasks));
    stop_scheduler();
}


// Start a gated task and a task after it, and see the second wait until the gate opens.
static void check_a_gated_task_holds_back_what_comes_after(rc_arena *tasks)
{
    rc_atomic_u32 first = {0};
    rc_atomic_u32 second = {0};
    rc_future gated = rc_task_run(count_one_once_open, &first, tasks);
    rc_future after = rc_task_run_after(count_one, &second, gated, tasks);

    // A task run too early would most likely have run in this time, though one that would run
    // only a little early could still slip through
    rc_thread_sleep_ns(10000000u);
    RC_CHECK(rc_atomic_u32_load(&second, RC_MEMORY_ORDER_RELAXED), ==, 0u);
    RC_CHECK_FALSE(rc_future_is_ready(after));
    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    RC_CHECK_TRUE(becomes_ready_by_itself(after));
    RC_CHECK(rc_atomic_u32_load(&second, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


RC_TEST_THREADS(scheduler, a_running_task_holds_back_what_comes_after, fix)
{
    start_scheduler(&fix->arena, 3, 0);
    check_a_gated_task_holds_back_what_comes_after(&fix->tasks);
    stop_scheduler();
}


// MANY_TASKS counting tasks, and one after them all that sees them finished.
static void check_fan_in(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_span_future futures = rc_span_future_make(MANY_TASKS, tasks);
    after_check check = {.before = futures.view};

    for (uint32_t i = 0; i < futures.num; i++) {
        rc_span_future_set(futures, i, rc_task_run(count_one, &count, tasks));
    }

    RC_CHECK_TRUE(finishes(rc_task_run_after_multiple(check_before_ran, &check, futures.view, tasks)));
    RC_CHECK(check.runs, ==, 1u);
    RC_CHECK_TRUE(check.all_ready_when_run);
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, (uint32_t)MANY_TASKS);
}


RC_TEST_STEP(scheduler, a_task_can_come_after_more_tasks_than_the_table_starts_with, fix)
{
    for_each_thread_count(1, check_fan_in, fix);
}


// A task after a gated task three times over, which runs once. With workers the gated task is
// running, so each copy takes a link.
static void check_duplicates(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future a = rc_task_run(count_one_once_open, &count, tasks);
    after_check check = {.before = RC_FUTURES(a)};
    rc_future after = rc_task_run_after_multiple(check_before_ran, &check, RC_FUTURES(a, a, a), tasks);

    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    RC_CHECK_TRUE(finishes(after));
    RC_CHECK(check.runs, ==, 1u);
    RC_CHECK_TRUE(check.all_ready_when_run);
}


RC_TEST_STEP(scheduler, a_task_can_come_after_the_same_task_twice, fix)
{
    for_each_thread_count(0, check_duplicates, fix);
}


// A task after COPIES copies of one pending task, more than the table holds, all taking links.
static void check_many_copies(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future a = rc_task_run(count_one, &count, tasks);
    rc_span_future copies = rc_span_future_make(COPIES, tasks);
    after_check check = {.before = RC_FUTURES(a)};

    for (uint32_t i = 0; i < copies.num; i++) {
        rc_span_future_set(copies, i, a);
    }

    RC_CHECK_TRUE(finishes(rc_task_run_after_multiple(check_before_ran, &check, copies.view, tasks)));
    RC_CHECK(check.runs, ==, 1u);
    RC_CHECK_TRUE(check.all_ready_when_run);
}


RC_TEST_STEP(scheduler, a_task_can_come_after_many_copies_of_one, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 1);
    check_many_copies(&fix->tasks);
    stop_scheduler();
}


// A chain that nobody waits for, which deinit has to see through.
static void check_deinit_finishes_a_chain(RC_TEST_GROUP_DATA(scheduler) *fix, uint32_t threads)
{
    rc_atomic_u32 count = {0};
    rc_future last = {0};

    start_scheduler(&fix->arena, threads, 0);
    for (uint32_t i = 0; i < CHAIN; i++) {
        last = rc_task_run_after(count_one, &count, last, &fix->tasks);
    }

    stop_scheduler();
    rc_arena_reset(&fix->arena);
    RC_CHECK_TRUE(rc_future_is_ready(last));
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, (uint32_t)CHAIN);
}


RC_TEST_STEP(scheduler, deinit_finishes_tasks_waiting_for_others, fix)
{
    for (uint32_t i = 0; i < RC_COUNT(thread_counts); i++) {
        check_deinit_finishes_a_chain(fix, thread_counts[i]);
    }
}


// A task that starts A, then M after A, which starts a task of its own and waits for it, then C
// after M, and waits for C: everything it waits for is its own.
typedef struct planning_task {
    rc_arena arena;
    outer_task middle;
    rc_atomic_u32 count;
    uint32_t count_after_wait;
} planning_task;


static void plan_and_wait(void *ctx)
{
    planning_task *planner = ctx;
    rc_future a = rc_task_run(count_one, &planner->count, &planner->arena);
    rc_future m = rc_task_run_after(wait_for_inner, &planner->middle, a, &planner->arena);
    rc_future c = rc_task_run_after(count_one, &planner->count, m, &planner->arena);

    rc_future_wait(c);
    planner->count_after_wait = rc_atomic_u32_load(&planner->count, RC_MEMORY_ORDER_RELAXED);
}


static void check_a_task_can_plan_and_wait(rc_arena *tasks)
{
    planning_task planner = {.arena = rc_arena_make_default(), .middle = {.arena = rc_arena_make_default()}};
    bool finished = finishes(rc_task_run(plan_and_wait, &planner, tasks));

    rc_arena_release(&planner.middle.arena);
    rc_arena_release(&planner.arena);
    RC_CHECK_TRUE(finished);
    RC_CHECK(planner.count_after_wait, ==, 2u);
    RC_CHECK(planner.middle.inner_count_after_wait, ==, 1u);
}


RC_TEST_STEP(scheduler, a_task_can_start_tasks_after_its_own_and_wait_for_them, fix)
{
    for_each_thread_count(0, check_a_task_can_plan_and_wait, fix);
}


// Two gated tasks running at once, so on different workers, and a task after both.
static void check_dependencies_finishing_on_different_threads(rc_arena *tasks)
{
    rc_atomic_u32 started = {0};
    rc_future a = rc_task_run(count_in_then_wait_for_the_gate, &started, tasks);
    rc_future b = rc_task_run(count_in_then_wait_for_the_gate, &started, tasks);
    after_check check = {.before = RC_FUTURES(a, b)};
    rc_future after = rc_task_run_after_multiple(check_before_ran, &check, check.before, tasks);
    bool both_started = count_reaches(&started, 2);

    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    RC_CHECK_TRUE(both_started);
    RC_CHECK_TRUE(finishes(after));
    RC_CHECK(check.runs, ==, 1u);
    RC_CHECK_TRUE(check.all_ready_when_run);
}


RC_TEST_THREADS(scheduler, a_task_can_come_after_tasks_on_different_threads, fix)
{
    start_scheduler(&fix->arena, 3, 0);
    check_dependencies_finishing_on_different_threads(&fix->tasks);
    stop_scheduler();
}


// Open the gate a little while after the thread starts.
static void open_the_gate_soon(void *ctx)
{
    (void)ctx;
    rc_thread_sleep_ns(10000000u);
    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
}


// Wait for f while a thread opens the gate, returning false if the thread would not start.
static bool wait_while_the_gate_opens(rc_future f)
{
    rc_thread opener = rc_thread_make(open_the_gate_soon, NULL);

    if (!rc_thread_is_valid(opener)) {
        return false;
    }

    rc_future_wait(f);
    rc_thread_join(&opener);
    return true;
}


// Wait for a task after a gated one the worker is running, with nothing for this thread to help
// with, so it has to sleep until the gate opens and the task after is ready to run. A lost wake
// would hang here rather than fail.
static void check_a_waiter_sleeps_until_it_can_go_on(rc_arena *tasks)
{
    rc_atomic_u32 started = {0};
    rc_atomic_u32 count = {0};
    rc_future gated = rc_task_run(count_in_then_wait_for_the_gate, &started, tasks);
    rc_future after = rc_task_run_after(count_one, &count, gated, tasks);

    RC_CHECK_TRUE(count_reaches(&started, 1));
    RC_CHECK_TRUE(wait_while_the_gate_opens(after));
    RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, 1u);
}


RC_TEST_THREADS(scheduler, a_waiter_sleeps_until_what_it_waits_for_can_run, fix)
{
    start_scheduler(&fix->arena, 1, 0);
    check_a_waiter_sleeps_until_it_can_go_on(&fix->tasks);
    stop_scheduler();
}


static void follow_first(void *ctx)
{
    submitting_thread *following = ctx;

    for (uint32_t i = 0; i < RACE_TASKS; i++) {
        if (i == RACE_HEAD_START) {
            (void)rc_atomic_u32_fetch_add(following->head_started, 1, RC_MEMORY_ORDER_RELEASE);
        }

        (void)rc_task_run_after(count_one, following->count, following->first, &following->arena);
    }
}


// Set the scheduler up in arena with threads workers, and start a gated counting task.
static rc_future start_with_a_gated_task(rc_arena *arena, uint32_t threads, rc_atomic_u32 *count, rc_arena *tasks)
{
    start_scheduler(arena, threads, 0);
    return rc_task_run(count_one_once_open, count, tasks);
}


// Set the scheduler up in arena with threads workers, have SUBMITTERS threads start tasks after a
// gated one, and open the gate once each has started a few, so some come before it finishes, some
// as it does and some after. Then join them and stop, returning how many threads started.
static uint32_t race_to_follow(rc_arena *arena, uint32_t threads, rc_atomic_u32 *count, rc_arena *tasks)
{
    rc_atomic_u32 head_started = {0};
    submitting_thread followers[SUBMITTERS] = {0};
    rc_thread following[SUBMITTERS] = {0};
    rc_future first = start_with_a_gated_task(arena, threads, count, tasks);

    for (uint32_t i = 0; i < SUBMITTERS; i++) {
        followers[i] = (submitting_thread) {
            .arena = rc_arena_make_default(),
            .first = first,
            .count = count,
            .head_started = &head_started
        };
        following[i] = rc_thread_make(follow_first, &followers[i]);
    }

    (void)count_reaches(&head_started, SUBMITTERS);
    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    return stop_then_release(followers, help_then_join(following));
}


RC_TEST_THREADS(scheduler, tasks_can_follow_one_just_as_it_finishes, fix)
{
    for (uint32_t round = 0; round < RACE_ROUNDS; round++) {
        for (uint32_t i = 0; i < RC_COUNT(thread_counts); i++) {
            rc_atomic_u32 count = {0};
            uint32_t started = race_to_follow(&fix->arena, thread_counts[i], &count, &fix->tasks);

            rc_arena_reset(&fix->arena);
            rc_arena_reset(&fix->tasks);
            RC_CHECK(started, ==, (uint32_t)SUBMITTERS);
            RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, (uint32_t)(SUBMITTERS * RACE_TASKS + 1));
        }
    }
}


// How long count_one_after_a_moment spins, which each call on a thread moves on, so finishes fall
// all about the moment the task after is being started.
static RC_THREAD_LOCAL uint32_t moment;


static void count_one_after_a_moment(void *ctx)
{
    moment = (moment + 7) % 64;
    for (uint32_t i = 0; i < moment; i++) {
        rc_spin_pause();
    }

    count_one(ctx);
}


// Start MANY_TASKS pairs of counting tasks, the second after the first, which a worker may well
// finish while the second is still being started.
static void submit_pairs(void *ctx)
{
    submitting_thread *submitting = ctx;

    for (uint32_t i = 0; i < MANY_TASKS; i++) {
        rc_future first = rc_task_run(count_one_after_a_moment, submitting->count, &submitting->arena);

        (void)rc_task_run_after(count_one, submitting->count, first, &submitting->arena);
    }
}


RC_TEST_THREADS(scheduler, tasks_can_follow_ones_that_finish_while_they_start, fix)
{
    for (uint32_t round = 0; round < PAIR_ROUNDS; round++) {
        for (uint32_t i = 0; i < RC_COUNT(thread_counts); i++) {
            rc_atomic_u32 count = {0};
            uint32_t started = run_submitters(&fix->arena, thread_counts[i], submit_pairs, &count);

            rc_arena_reset(&fix->arena);
            RC_CHECK(started, ==, (uint32_t)SUBMITTERS);
            RC_CHECK(rc_atomic_u32_load(&count, RC_MEMORY_ORDER_RELAXED), ==, (uint32_t)(2 * SUBMITTERS * MANY_TASKS));
        }
    }
}


// ---- parallel for ----

enum {
    NESTED_OUTER = 8,
    NESTED_INNER = 100,
    COMPANY_PIECES = 8
};

// A range's size and grain, for a parallel for to cover.
typedef struct range_case {
    uint32_t count;
    uint32_t grain;
} range_case;

static const range_case range_cases[] = {
    {.count = 1, .grain = 0},
    {.count = 7, .grain = 0},
    {.count = 1000, .grain = 0},
    {.count = 100003, .grain = 0},
    {.count = 1000, .grain = 1},
    {.count = 1000, .grain = 64},
    {.count = 1000, .grain = 1000},
    {.count = 1000, .grain = 5000},
    {.count = 100000, .grain = 10},
    {.count = 1000000, .grain = 1}
};

// What a parallel for's pieces saw: how often each element was visited, how many pieces there
// were, the smallest and biggest, where they began and ended, and how many ran before what the
// parallel for came after had finished.
typedef struct range_marks {
    rc_span_u8 visits;
    rc_view_future before;
    uint32_t count;
    rc_atomic_u32 pieces;
    rc_atomic_u32 smallest;
    rc_atomic_u32 biggest;
    rc_atomic_u32 starting_at_0;
    rc_atomic_u32 ending_at_count;
    rc_atomic_u64 covered;
    rc_atomic_u32 early_pieces;
} range_marks;


// Marks for a range of count, visiting elements in visits, if it is not empty.
static range_marks make_marks(uint32_t count, rc_span_u8 visits, rc_view_future before)
{
    return (range_marks) {
        .visits = visits,
        .before = before,
        .count = count,
        .smallest = rc_atomic_u32_make(UINT32_MAX)
    };
}


// Record value in least, if it is the least yet.
static void note_least(rc_atomic_u32 *least, uint32_t value)
{
    uint32_t seen = rc_atomic_u32_load(least, RC_MEMORY_ORDER_RELAXED);

    while (seen > value) {
        seen = rc_atomic_u32_compare_exchange(least, seen, value, RC_MEMORY_ORDER_RELAXED);
    }
}


// Count a visit to each element of visits from begin up to end.
static void visit_range(rc_span_u8 visits, uint32_t begin, uint32_t end)
{
    for (uint32_t i = begin; i < end; i++) {
        rc_span_u8_set(visits, i, (uint8_t)(rc_span_u8_get(visits, i) + 1));
    }
}


static void mark_range(void *ctx, uint32_t begin, uint32_t end)
{
    range_marks *marks = ctx;
    uint32_t size = end - begin;

    if (!rc_span_u8_is_empty(marks->visits)) {
        visit_range(marks->visits, begin, end);
    }

    (void)rc_atomic_u32_fetch_add(&marks->pieces, 1, RC_MEMORY_ORDER_RELAXED);
    (void)rc_atomic_u32_fetch_add(&marks->starting_at_0, begin == 0 ? 1u : 0u, RC_MEMORY_ORDER_RELAXED);
    (void)rc_atomic_u32_fetch_add(&marks->ending_at_count, end == marks->count ? 1u : 0u, RC_MEMORY_ORDER_RELAXED);
    (void)rc_atomic_u64_fetch_add(&marks->covered, size, RC_MEMORY_ORDER_RELAXED);
    note_least(&marks->smallest, size);
    note_most(&marks->biggest, size);
    if (!all_ready(marks->before)) {
        (void)rc_atomic_u32_fetch_add(&marks->early_pieces, 1, RC_MEMORY_ORDER_RELAXED);
    }
}


// How many pieces a range of count makes with grain, which is not 0: as many of grain as fit, but
// at least one, and never more than there are elements or RC_SCHEDULER_MAX_PIECES.
static uint32_t pieces_for(uint32_t count, uint32_t grain)
{
    uint32_t fit = count / grain;
    uint32_t at_least_one = fit != 0 ? fit : 1;

    return at_least_one < RC_SCHEDULER_MAX_PIECES ? at_least_one : RC_SCHEDULER_MAX_PIECES;
}


// Check that the pieces marks recorded cover its range, split evenly with grain.
static void check_the_pieces(const range_marks *marks, uint32_t grain)
{
    uint32_t count = marks->count;
    uint32_t pieces = rc_atomic_u32_load(&marks->pieces, RC_MEMORY_ORDER_RELAXED);
    uint32_t smallest = rc_atomic_u32_load(&marks->smallest, RC_MEMORY_ORDER_RELAXED);
    uint32_t biggest = rc_atomic_u32_load(&marks->biggest, RC_MEMORY_ORDER_RELAXED);

    RC_CHECK(rc_atomic_u64_load(&marks->covered, RC_MEMORY_ORDER_RELAXED), ==, (uint64_t)count);
    RC_CHECK(rc_atomic_u32_load(&marks->starting_at_0, RC_MEMORY_ORDER_RELAXED), ==, 1u);
    RC_CHECK(rc_atomic_u32_load(&marks->ending_at_count, RC_MEMORY_ORDER_RELAXED), ==, 1u);
    RC_CHECK(biggest - smallest, <=, 1u);
    RC_CHECK(smallest, >=, 1u);
    if (grain != 0) {
        RC_CHECK(pieces, ==, pieces_for(count, grain));
    }

    // Pieces hold at least grain, and less than twice that unless the limit on pieces made them big
    if (grain != 0 && count >= grain && pieces < RC_SCHEDULER_MAX_PIECES) {
        RC_CHECK(smallest, >=, grain);
        RC_CHECK((uint64_t)biggest, <, 2 * (uint64_t)grain);
    }

    // Left to size its own pieces, it splits a big range
    if (grain == 0 && count >= 1000) {
        RC_CHECK(pieces, >=, 2u);
    }
}


// Cover a range, and see every element visited exactly once, in pieces of the right sizes.
static void check_a_range(range_case range, rc_arena *tasks)
{
    range_marks marks = make_marks(range.count, rc_span_u8_make_zero(range.count, tasks), (rc_view_future) {0});
    bool finished = finishes(rc_task_parallel_for(mark_range, &marks, range.count, range.grain, tasks));

    RC_CHECK_TRUE(finished);
    RC_CHECK_TRUE(all_bytes(marks.visits, 1));
    check_the_pieces(&marks, range.grain);
}


static void check_every_range(rc_arena *tasks)
{
    for (uint32_t i = 0; i < RC_COUNT(range_cases); i++) {
        check_a_range(range_cases[i], tasks);
    }
}


RC_TEST_STEP(scheduler, a_parallel_for_visits_every_element_once_in_even_pieces, fix)
{
    for_each_thread_count(0, check_every_range, fix);
}


static const range_case huge_cases[] = {
    {.count = UINT32_MAX, .grain = UINT32_MAX},
    {.count = UINT32_MAX, .grain = UINT32_MAX - 1},
    {.count = UINT32_MAX, .grain = 1u << 31},
    {.count = UINT32_MAX, .grain = 0},
    {.count = UINT32_MAX - 1, .grain = 7}
};


// Ranges as big as there are, whose pieces only record where they are, without visiting anything.
static void check_huge_ranges(rc_arena *tasks)
{
    for (uint32_t i = 0; i < RC_COUNT(huge_cases); i++) {
        range_marks marks = make_marks(huge_cases[i].count, (rc_span_u8) {0}, (rc_view_future) {0});

        RC_CHECK_TRUE(finishes(rc_task_parallel_for(mark_range, &marks, huge_cases[i].count, huge_cases[i].grain, tasks)));
        check_the_pieces(&marks, huge_cases[i].grain);
    }
}


RC_TEST_STEP(scheduler, a_parallel_for_splits_the_biggest_ranges, fix)
{
    for_each_thread_count(0, check_huge_ranges, fix);
}


static void check_a_parallel_for_of_nothing(rc_arena *tasks)
{
    range_marks marks = make_marks(0, (rc_span_u8) {0}, (rc_view_future) {0});
    rc_future f = rc_task_parallel_for(mark_range, &marks, 0, 0, tasks);

    RC_CHECK_TRUE(rc_future_is_ready(f));
    RC_CHECK_FALSE(rc_scheduler_help());
    RC_CHECK(rc_atomic_u32_load(&marks.pieces, RC_MEMORY_ORDER_RELAXED), ==, 0u);
}


RC_TEST_STEP(scheduler, a_parallel_for_of_nothing_is_ready_at_once, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    check_a_parallel_for_of_nothing(&fix->tasks);
    stop_scheduler();
}


// A parallel for after a list of a finished task, two pending ones and {0}, which must run no piece
// until both pending ones have.
static void check_a_parallel_for_after_a_mixed_list(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future done = finished_task(&count, tasks);
    rc_future first = rc_task_run(count_one, &count, tasks);
    rc_future second = rc_task_run(count_one, &count, tasks);
    rc_view_future before = RC_FUTURES(done, first, {0}, second);
    range_marks marks = make_marks(1000, rc_span_u8_make_zero(1000, tasks), before);
    rc_future after = rc_task_parallel_for_after(mark_range, &marks, 1000, 10, before, tasks);

    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK(rc_atomic_u32_load(&marks.pieces, RC_MEMORY_ORDER_RELAXED), ==, 0u);
    RC_CHECK_FALSE(rc_future_is_ready(after));
    RC_CHECK_TRUE(finishes(after));
    RC_CHECK(rc_atomic_u32_load(&marks.early_pieces, RC_MEMORY_ORDER_RELAXED), ==, 0u);
    RC_CHECK_TRUE(all_bytes(marks.visits, 1));
}


RC_TEST_STEP(scheduler, a_parallel_for_waits_for_everything_it_comes_after, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    check_a_parallel_for_after_a_mixed_list(&fix->tasks);
    stop_scheduler();
}


// A parallel for after a gated task a worker is running, which must not start a piece until the
// gate opens.
static void check_a_parallel_for_waits_for_a_running_task(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future gated = rc_task_run(count_one_once_open, &count, tasks);
    rc_view_future before = RC_FUTURES(gated);
    range_marks marks = make_marks(1000, rc_span_u8_make_zero(1000, tasks), before);
    rc_future after = rc_task_parallel_for_after(mark_range, &marks, 1000, 10, before, tasks);

    // A piece run too early would most likely have run in this time
    rc_thread_sleep_ns(10000000u);
    RC_CHECK(rc_atomic_u32_load(&marks.pieces, RC_MEMORY_ORDER_RELAXED), ==, 0u);
    rc_atomic_bool_store(&gate_open, true, RC_MEMORY_ORDER_RELEASE);
    RC_CHECK_TRUE(finishes(after));
    RC_CHECK(rc_atomic_u32_load(&marks.early_pieces, RC_MEMORY_ORDER_RELAXED), ==, 0u);
    RC_CHECK_TRUE(all_bytes(marks.visits, 1));
}


RC_TEST_THREADS(scheduler, a_parallel_for_waits_for_a_task_still_running, fix)
{
    start_scheduler(&fix->arena, 3, 0);
    check_a_parallel_for_waits_for_a_running_task(&fix->tasks);
    stop_scheduler();
}


// A parallel for of nothing after a pending task, whose future must still wait for it.
static void check_an_empty_parallel_for_still_waits(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    rc_future first = rc_task_run(count_one, &count, tasks);
    range_marks marks = make_marks(0, (rc_span_u8) {0}, RC_FUTURES(first));
    rc_future empty = rc_task_parallel_for_after(mark_range, &marks, 0, 0, marks.before, tasks);

    RC_CHECK_FALSE(rc_future_is_ready(empty));
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_FALSE(rc_future_is_ready(empty));
    RC_CHECK_TRUE(rc_scheduler_help());
    RC_CHECK_TRUE(rc_future_is_ready(empty));
    RC_CHECK_FALSE(rc_scheduler_help());
    RC_CHECK(rc_atomic_u32_load(&marks.pieces, RC_MEMORY_ORDER_RELAXED), ==, 0u);
}


RC_TEST_STEP(scheduler, an_empty_parallel_for_still_waits_for_what_it_comes_after, fix)
{
    start_scheduler(&fix->arena, RC_SCHEDULER_NO_THREADS, 0);
    check_an_empty_parallel_for_still_waits(&fix->tasks);
    stop_scheduler();
}


// Two spans, the second filled from the first by a parallel for after the one that filled it.
typedef struct chained_spans {
    rc_span_u32 first;
    rc_span_u32 second;
} chained_spans;


static void fill_first(void *ctx, uint32_t begin, uint32_t end)
{
    const chained_spans *spans = ctx;

    for (uint32_t i = begin; i < end; i++) {
        rc_span_u32_set(spans->first, i, i * 3);
    }
}


static void fill_second(void *ctx, uint32_t begin, uint32_t end)
{
    const chained_spans *spans = ctx;

    for (uint32_t i = begin; i < end; i++) {
        rc_span_u32_set(spans->second, i, rc_span_u32_get(spans->first, i) + 1);
    }
}


// Whether second holds what fill_second makes, given fill_first.
static bool is_chained(rc_span_u32 second)
{
    for (uint32_t i = 0; i < second.num; i++) {
        if (rc_span_u32_get(second, i) != i * 3 + 1) {
            return false;
        }
    }

    return true;
}


static void check_parallel_fors_in_a_chain(rc_arena *tasks)
{
    chained_spans spans = {.first = rc_span_u32_make_zero(MANY_TASKS, tasks), .second = rc_span_u32_make_zero(MANY_TASKS, tasks)};
    rc_future first = rc_task_parallel_for(fill_first, &spans, MANY_TASKS, 16, tasks);
    rc_future second = rc_task_parallel_for_after(fill_second, &spans, MANY_TASKS, 16, RC_FUTURES(first), tasks);

    RC_CHECK_TRUE(finishes(second));
    RC_CHECK_TRUE(is_chained(spans.second));
}


RC_TEST_STEP(scheduler, parallel_fors_can_follow_one_another, fix)
{
    for_each_thread_count(0, check_parallel_fors_in_a_chain, fix);
}


// Each piece of an outer parallel for runs an inner one over its own part of the visits and waits.
static void visit_inner(void *ctx, uint32_t begin, uint32_t end)
{
    visit_range(*(const rc_span_u8 *)ctx, begin, end);
}


static void run_inner(void *ctx, uint32_t begin, uint32_t end)
{
    const rc_span_u8 *visits = ctx;

    for (uint32_t i = begin; i < end; i++) {
        rc_span_u8 *part = rc_arena_alloc(rc_task_scratch(), sizeof(*part));

        *part = rc_span_u8_subspan(*visits, i * NESTED_INNER, (i + 1) * NESTED_INNER);
        rc_future_wait(rc_task_parallel_for(visit_inner, part, NESTED_INNER, 7, rc_task_scratch()));
    }
}


static void check_nested_parallel_fors(rc_arena *tasks)
{
    rc_span_u8 visits = rc_span_u8_make_zero(NESTED_OUTER * NESTED_INNER, tasks);

    RC_CHECK_TRUE(finishes(rc_task_parallel_for(run_inner, &visits, NESTED_OUTER, 1, tasks)));
    RC_CHECK_TRUE(all_bytes(visits, 1));
}


RC_TEST_STEP(scheduler, a_parallel_for_can_run_inside_another, fix)
{
    for_each_thread_count(0, check_nested_parallel_fors, fix);
}


// Pieces that each wait, up to our patience, for another to be running at the same time, until one
// has seen it, and count those that did.
// A splitter that ran every piece itself would leave each alone.
typedef struct company {
    rc_atomic_u32 running;
    rc_atomic_u32 saw_company;
} company;


// Whether a piece has another running alongside it, or one has already seen that.
static bool has_company(company *pieces)
{
    return rc_atomic_u32_load(&pieces->running, RC_MEMORY_ORDER_SEQ_CST) >= 2 ||
        rc_atomic_u32_load(&pieces->saw_company, RC_MEMORY_ORDER_SEQ_CST) != 0;
}


static void wait_for_company(void *ctx, uint32_t begin, uint32_t end)
{
    company *pieces = ctx;
    uint64_t start = rc_time_now_ns();

    (void)begin;
    (void)end;
    (void)rc_atomic_u32_fetch_add(&pieces->running, 1, RC_MEMORY_ORDER_SEQ_CST);
    while (!has_company(pieces) && rc_time_now_ns() - start < patience_ns) {
        rc_thread_yield();
    }

    if (rc_atomic_u32_load(&pieces->running, RC_MEMORY_ORDER_SEQ_CST) >= 2) {
        (void)rc_atomic_u32_fetch_add(&pieces->saw_company, 1, RC_MEMORY_ORDER_SEQ_CST);
    }

    (void)rc_atomic_u32_fetch_sub(&pieces->running, 1, RC_MEMORY_ORDER_SEQ_CST);
}


static void check_pieces_run_at_once(rc_arena *tasks)
{
    company pieces = {0};

    RC_CHECK_TRUE(finishes(rc_task_parallel_for(wait_for_company, &pieces, COMPANY_PIECES, 1, tasks)));
    RC_CHECK(rc_atomic_u32_load(&pieces.saw_company, RC_MEMORY_ORDER_RELAXED), >=, 1u);
}


RC_TEST_THREADS(scheduler, a_parallel_for_runs_pieces_on_several_threads_at_once, fix)
{
    start_scheduler(&fix->arena, 3, 0);
    check_pieces_run_at_once(&fix->tasks);
    stop_scheduler();
}


// ---- bursts ----

enum {
    BURST_ROUNDS = 24,
    BURST_TASKS = 3
};

// Tasks that each wait, up to our patience, until every one of a burst is running at once, and
// count those that saw it. Each counts itself finished last, so that once all have, none touches
// the burst again.
typedef struct burst {
    rc_atomic_u32 running;
    rc_atomic_u32 saw_all;
    rc_atomic_u32 finished;
} burst;


static void wait_for_the_whole_burst(void *ctx)
{
    burst *tasks = ctx;

    (void)rc_atomic_u32_fetch_add(&tasks->running, 1, RC_MEMORY_ORDER_RELEASE);
    if (count_reaches(&tasks->running, BURST_TASKS)) {
        (void)rc_atomic_u32_fetch_add(&tasks->saw_all, 1, RC_MEMORY_ORDER_RELAXED);
    }

    (void)rc_atomic_u32_fetch_add(&tasks->finished, 1, RC_MEMORY_ORDER_RELEASE);
}


// Start BURST_TASKS tasks that wait for one another, and wait, never helping, for all to finish.
static bool start_a_burst(burst *together, rc_arena *tasks)
{
    for (uint32_t i = 0; i < BURST_TASKS; i++) {
        (void)rc_task_run(wait_for_the_whole_burst, together, tasks);
    }

    return count_reaches(&together->finished, BURST_TASKS);
}


// Run a quick task to the end, so a worker is likely looking for another, then start a burst of
// tasks that can only all finish well if every worker runs one, with this thread never helping.
// Returns 1 if every task of the burst saw all of them running at once.
static uint32_t run_a_burst(rc_arena *tasks)
{
    rc_atomic_u32 count = {0};
    burst together = {0};
    bool quick_finished = becomes_ready_by_itself(rc_task_run(count_one, &count, tasks));
    bool burst_finished = start_a_burst(&together, tasks);

    RC_CHECK_TRUE(quick_finished);
    RC_CHECK_TRUE(burst_finished);
    return rc_atomic_u32_load(&together.saw_all, RC_MEMORY_ORDER_RELAXED) == BURST_TASKS ? 1u : 0u;
}


RC_TEST_THREADS(scheduler, a_burst_reaches_every_worker, fix)
{
    uint32_t whole_bursts = 0;

    start_scheduler(&fix->arena, BURST_TASKS, 0);
    for (uint32_t round = 0; round < BURST_ROUNDS; round++) {
        whole_bursts += run_a_burst(&fix->tasks);
    }

    stop_scheduler();
    RC_CHECK(whole_bursts, ==, (uint32_t)BURST_ROUNDS);
}
