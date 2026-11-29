// scheduler.c
//
// The scheduler, which there is one of. Tasks live in a table of slots that grows by chunks, each
// as big as the table so far, so a slot never moves and an index finds its chunk with one count
// of leading zeros. Free slots form a list, and tasks waiting to run form a queue, linked both
// ways: workers and helpers take from the front, the oldest, and a thread waiting for a future
// takes that future's own task out of the middle, or else the newest from the back. Each has a
// mutex, held only for a few instructions.
//
// Finishing a task moves its slot's generation on, which is what makes its futures ready, and then
// frees the slot. Generations carry how many times the scheduler has been set up in their top
// bits, so a future from before a deinit never matches a slot after it. Every thread that sleeps
// does so on one word, the epoch, which moves on whenever a sleeper may have something to wake
// for: a task to run, or for a waiter, a task finishing. A sleeper counts itself before its last
// look for either, and whoever makes one checks the count after, so one always sees the other.
//
// Every thread running a task has a scratch arena. Workers keep one for good, and any other thread
// borrows one from a pool for as long as it runs the task.

#include "richc/thread/scheduler.h"

#include "platform/futex.h"
#include "richc/math/math.h"
#include "richc/thread/mutex.h"
#include "richc/thread/thread.h"

enum {
    RC_SCHEDULER_DEFAULT_SLOTS = 4096,
    RC_SCHEDULER_FEWEST_SLOTS = 16,   // the first chunk is never smaller
    RC_SCHEDULER_CHUNKS = 32,
    RC_SCHEDULER_INIT_SHIFT = 40      // generations count inits from this bit up, lifetimes below
};

// A place in the table for one task.
typedef struct rc_task_slot {
    rc_task_fn *fn;
    void *ctx;
    rc_atomic_u64 gen;   // odd while a task is pending here
    uint32_t next;       // the next slot in the free list, or the next newer in the queue
    uint32_t prev;       // the next older slot in the queue
    bool is_queued;      // whether its task is in the queue, waiting to run
} rc_task_slot;

#define RC_ARRAY_TYPE rc_task_slot
#define RC_ARRAY_NAME task_slot
#include "richc/array.template.h"

#define RC_ARRAY_TYPE rc_thread
#define RC_ARRAY_NAME thread
#include "richc/array.template.h"

// A scratch arena, lent to a thread while it runs tasks. A thread holds on to its arena by address,
// so the spares are a list of them rather than a table that might move.
typedef struct rc_task_scratch_arena {
    rc_arena arena;
    struct rc_task_scratch_arena *next;   // the next spare one
} rc_task_scratch_arena;

// Whether a thread waiting for something can stop.
typedef bool rc_scheduler_test(const void *ctx);

// Take a task out of the queue for a waiting thread, returning its slot, or RC_INDEX_NONE.
typedef uint32_t rc_scheduler_pick(const void *ctx);

typedef struct rc_scheduler {
    rc_arena *arena;
    rc_span_thread workers;
    uint32_t chunk_shift;   // the first chunk holds 2^chunk_shift slots
    uint64_t gen_base;      // every slot's first generation, for this init
    bool is_running;

    // Guards the arena, the table growing, the free list and the spare scratch arenas
    rc_mutex lock;
    uint32_t chunk_count;
    uint32_t free_head;
    rc_task_scratch_arena *spare_scratch;
    rc_atomic_ptr chunks[RC_SCHEDULER_CHUNKS];   // each chunk's slots, read without the lock

    // Guards the queue
    rc_mutex queue_lock;
    uint32_t queue_head;   // the oldest
    uint32_t queue_tail;   // the newest

    rc_atomic_u32 pending;    // tasks started and not finished
    rc_atomic_u32 epoch;      // what every sleeper sleeps on
    rc_atomic_u32 sleepers;   // threads asleep on the epoch, or about to be
    rc_atomic_u32 waiters;    // those of them waiting for tasks to finish
    rc_atomic_bool is_stopping;
} rc_scheduler;

static rc_scheduler rc_sched;

// How many times the scheduler has been set up, which outlives each deinit.
static uint32_t rc_scheduler_inits;

// The scratch arena of the task this thread is running, or NULL.
static RC_THREAD_LOCAL rc_task_scratch_arena *rc_scheduler_thread_scratch;


// ---- the table ----

// Which chunk holds slot index.
static uint32_t rc_scheduler_chunk_of(uint32_t index)
{
    uint32_t above = index >> rc_sched.chunk_shift;

    return above == 0 ? 0 : 32 - rc_clz_u32(above);
}


// The index of chunk's first slot.
static uint32_t rc_scheduler_chunk_start(uint32_t chunk)
{
    return chunk == 0 ? 0 : 1u << (rc_sched.chunk_shift + chunk - 1);
}


// How many slots chunk holds: as many as come before it, apart from the first.
static uint32_t rc_scheduler_chunk_size(uint32_t chunk)
{
    return chunk == 0 ? 1u << rc_sched.chunk_shift : rc_scheduler_chunk_start(chunk);
}


// The slots of chunk, or none if it has not been added. The table keeps only where they start, as
// an atomic can hold no more, and their number follows from chunk.
static rc_span_task_slot rc_scheduler_chunk(uint32_t chunk)
{
    rc_task_slot *data = rc_atomic_ptr_load(&rc_sched.chunks[chunk], RC_MEMORY_ORDER_ACQUIRE);

    return rc_span_task_slot_from_ptr(data, data ? rc_scheduler_chunk_size(chunk) : 0);
}


static rc_task_slot *rc_task_slot_at(uint32_t index)
{
    uint32_t chunk = rc_scheduler_chunk_of(index);

    return rc_span_task_slot_at(rc_scheduler_chunk(chunk), index - rc_scheduler_chunk_start(chunk));
}


// The generation of slot index, or 0 if the table has no such slot, as a future from a bigger table
// before a deinit may name.
static uint64_t rc_scheduler_gen_at(uint32_t index)
{
    uint32_t chunk = rc_scheduler_chunk_of(index);
    rc_span_task_slot slots = rc_scheduler_chunk(chunk);
    uint32_t offset = index - rc_scheduler_chunk_start(chunk);

    return offset < slots.num ? rc_atomic_u64_load(&rc_span_task_slot_at(slots, offset)->gen, RC_MEMORY_ORDER_SEQ_CST) : 0;
}


// The slots of a chunk that starts at index start, not yet set up.
static rc_span_task_slot rc_scheduler_locked_make_slots(uint32_t start, uint32_t count)
{
    RC_PANIC(start + count <= RC_SCHEDULER_MAX_SLOTS);

    return rc_span_task_slot_make(count, rc_sched.arena);
}


// Add a chunk of free slots to the table, as many as it holds already, the lowest first in line.
static void rc_scheduler_locked_grow(void)
{
    uint32_t chunk = rc_sched.chunk_count;
    uint32_t start = rc_scheduler_chunk_start(chunk);
    rc_span_task_slot slots = rc_scheduler_locked_make_slots(start, rc_scheduler_chunk_size(chunk));

    for (uint32_t i = 0; i < slots.num; i++) {
        uint32_t next = i + 1 < slots.num ? start + i + 1 : rc_sched.free_head;

        *rc_span_task_slot_at(slots, i) = (rc_task_slot) {.gen = rc_atomic_u64_make(rc_sched.gen_base), .next = next};
    }

    rc_atomic_ptr_store(&rc_sched.chunks[chunk], slots.data, RC_MEMORY_ORDER_RELEASE);
    rc_sched.free_head = start;
    rc_sched.chunk_count = chunk + 1;
}


// Take the first free slot, which there is.
static uint32_t rc_scheduler_locked_pop_free(void)
{
    uint32_t index = rc_sched.free_head;

    rc_sched.free_head = rc_task_slot_at(index)->next;
    return index;
}


static uint32_t rc_scheduler_locked_take_slot(void)
{
    if (rc_sched.free_head == RC_INDEX_NONE) {
        rc_scheduler_locked_grow();
    }

    return rc_scheduler_locked_pop_free();
}


// Unlock lock, passing value on, so a call can let it go as it returns.
static uint32_t rc_scheduler_unlock_u32(rc_mutex *lock, uint32_t value)
{
    rc_mutex_unlock(lock);
    return value;
}


static uint32_t rc_scheduler_take_slot(void)
{
    rc_mutex_lock(&rc_sched.lock);
    return rc_scheduler_unlock_u32(&rc_sched.lock, rc_scheduler_locked_take_slot());
}


static void rc_scheduler_free_slot(uint32_t index)
{
    rc_mutex_lock(&rc_sched.lock);
    rc_task_slot_at(index)->next = rc_sched.free_head;
    rc_sched.free_head = index;
    rc_mutex_unlock(&rc_sched.lock);
}


// ---- sleeping and waking ----

// Move the epoch on, so that a thread about to sleep on it does not.
static void rc_scheduler_tick(void)
{
    (void)rc_atomic_u32_fetch_add(&rc_sched.epoch, 1, RC_MEMORY_ORDER_SEQ_CST);
}


// Wake a sleeper, if there is one, as there is a task to run.
static void rc_scheduler_wake_for_work(void)
{
    if (rc_atomic_u32_load(&rc_sched.sleepers, RC_MEMORY_ORDER_SEQ_CST) != 0) {
        rc_scheduler_tick();
        (void)rc_futex_wake_one(&rc_sched.epoch);
    }
}


// Wake every waiter, if there are any, as a task has finished.
static void rc_scheduler_wake_waiters(void)
{
    if (rc_atomic_u32_load(&rc_sched.waiters, RC_MEMORY_ORDER_SEQ_CST) != 0) {
        rc_scheduler_tick();
        rc_futex_wake_all(&rc_sched.epoch);
    }
}


// ---- the queue ----

// Put slot index's task at the back of the queue, the newest.
static void rc_scheduler_locked_push(uint32_t index)
{
    rc_task_slot *slot = rc_task_slot_at(index);

    slot->prev = rc_sched.queue_tail;
    slot->next = RC_INDEX_NONE;
    slot->is_queued = true;
    if (rc_sched.queue_tail == RC_INDEX_NONE) {
        rc_sched.queue_head = index;
    } else {
        rc_task_slot_at(rc_sched.queue_tail)->next = index;
    }

    rc_sched.queue_tail = index;
}


// Take slot index's task out of the queue, wherever it is, and return index.
static uint32_t rc_scheduler_locked_unlink(uint32_t index)
{
    rc_task_slot *slot = rc_task_slot_at(index);

    if (slot->prev == RC_INDEX_NONE) {
        rc_sched.queue_head = slot->next;
    } else {
        rc_task_slot_at(slot->prev)->next = slot->next;
    }

    if (slot->next == RC_INDEX_NONE) {
        rc_sched.queue_tail = slot->prev;
    } else {
        rc_task_slot_at(slot->next)->prev = slot->prev;
    }

    slot->is_queued = false;
    return index;
}


static uint32_t rc_scheduler_locked_take_oldest(void)
{
    return rc_sched.queue_head == RC_INDEX_NONE ? RC_INDEX_NONE : rc_scheduler_locked_unlink(rc_sched.queue_head);
}


static uint32_t rc_scheduler_locked_take_newest(void)
{
    return rc_sched.queue_tail == RC_INDEX_NONE ? RC_INDEX_NONE : rc_scheduler_locked_unlink(rc_sched.queue_tail);
}


// Whether f's task is in the queue, waiting to run. f names a slot in the table, as it is pending.
static bool rc_scheduler_locked_is_queued(rc_future f)
{
    rc_task_slot *slot = rc_task_slot_at(f.index_);

    return slot->is_queued && rc_atomic_u64_load(&slot->gen, RC_MEMORY_ORDER_RELAXED) == f.gen_;
}


// Take f's task if it is still waiting to run, as that is what the waiter needs, and otherwise the
// newest, which the waiter's own task most likely started.
static uint32_t rc_scheduler_locked_take_for(rc_future f)
{
    return rc_scheduler_locked_is_queued(f) ? rc_scheduler_locked_unlink(f.index_) : rc_scheduler_locked_take_newest();
}


static void rc_scheduler_push(uint32_t index)
{
    rc_mutex_lock(&rc_sched.queue_lock);
    rc_scheduler_locked_push(index);
    rc_mutex_unlock(&rc_sched.queue_lock);
    rc_scheduler_wake_for_work();
}


static uint32_t rc_scheduler_take_oldest(const void *ctx)
{
    (void)ctx;
    rc_mutex_lock(&rc_sched.queue_lock);
    return rc_scheduler_unlock_u32(&rc_sched.queue_lock, rc_scheduler_locked_take_oldest());
}


// Take a task for a thread waiting for the future at ctx.
static uint32_t rc_scheduler_take_for(const void *ctx)
{
    rc_mutex_lock(&rc_sched.queue_lock);
    return rc_scheduler_unlock_u32(&rc_sched.queue_lock, rc_scheduler_locked_take_for(*(const rc_future *)ctx));
}


static bool rc_scheduler_has_queued(void)
{
    rc_mutex_lock(&rc_sched.queue_lock);
    return rc_scheduler_unlock_u32(&rc_sched.queue_lock, rc_sched.queue_head) != RC_INDEX_NONE;
}


// ---- scratch arenas ----

static rc_task_scratch_arena *rc_scheduler_locked_new_scratch(void)
{
    rc_task_scratch_arena *scratch = rc_arena_alloc(rc_sched.arena, sizeof(*scratch));

    *scratch = (rc_task_scratch_arena) {.arena = rc_arena_make_default()};
    return scratch;
}


static rc_task_scratch_arena *rc_scheduler_locked_borrow_scratch(void)
{
    rc_task_scratch_arena *spare = rc_sched.spare_scratch;

    if (!spare) {
        return rc_scheduler_locked_new_scratch();
    }

    rc_sched.spare_scratch = spare->next;
    return spare;
}


// Unlock lock, passing scratch on.
static rc_task_scratch_arena *rc_scheduler_unlock_scratch(rc_mutex *lock, rc_task_scratch_arena *scratch)
{
    rc_mutex_unlock(lock);
    return scratch;
}


static rc_task_scratch_arena *rc_scheduler_borrow_scratch(void)
{
    rc_mutex_lock(&rc_sched.lock);
    return rc_scheduler_unlock_scratch(&rc_sched.lock, rc_scheduler_locked_borrow_scratch());
}


static void rc_scheduler_return_scratch(rc_task_scratch_arena *scratch)
{
    rc_mutex_lock(&rc_sched.lock);
    scratch->next = rc_sched.spare_scratch;
    rc_sched.spare_scratch = scratch;
    rc_mutex_unlock(&rc_sched.lock);
}


// Release the scratch arenas, every one of them spare once nothing is running.
static void rc_scheduler_release_scratch(void)
{
    for (rc_task_scratch_arena *scratch = rc_sched.spare_scratch; scratch; scratch = scratch->next) {
        rc_arena_release(&scratch->arena);
    }
}


// ---- running tasks ----

// The task in slot index has returned: make its futures ready and free the slot.
static void rc_scheduler_finish(uint32_t index)
{
    (void)rc_atomic_u64_fetch_add(&rc_task_slot_at(index)->gen, 1, RC_MEMORY_ORDER_SEQ_CST);
    rc_scheduler_free_slot(index);
    (void)rc_atomic_u32_fetch_sub(&rc_sched.pending, 1, RC_MEMORY_ORDER_SEQ_CST);
    rc_scheduler_wake_waiters();
}


// Run the task in slot index with scratch, which goes back to where it was after, and finish it.
static void rc_scheduler_run_with(uint32_t index, rc_arena *scratch)
{
    rc_task_slot *slot = rc_task_slot_at(index);
    rc_arena_mark mark = rc_arena_save(scratch);

    slot->fn(slot->ctx);
    rc_arena_restore(scratch, mark);
    rc_scheduler_finish(index);
}


static void rc_scheduler_run(uint32_t index)
{
    // A worker, or a thread already running a task, has its scratch arena
    if (rc_scheduler_thread_scratch) {
        rc_scheduler_run_with(index, &rc_scheduler_thread_scratch->arena);
        return;
    }

    rc_scheduler_thread_scratch = rc_scheduler_borrow_scratch();
    rc_scheduler_run_with(index, &rc_scheduler_thread_scratch->arena);
    rc_scheduler_return_scratch(rc_scheduler_thread_scratch);
    rc_scheduler_thread_scratch = NULL;
}


// Run the task that pick takes, returning false if it took none.
static bool rc_scheduler_run_one(rc_scheduler_pick *pick, const void *ctx)
{
    uint32_t index = pick(ctx);

    if (index == RC_INDEX_NONE) {
        return false;
    }

    rc_scheduler_run(index);
    return true;
}


// Sleep until there may be a task to run, or done may say waiting is over. A waiter counts itself
// among those that a task finishing wakes.
static void rc_scheduler_sleep(rc_scheduler_test *done, const void *ctx, bool is_waiter)
{
    uint32_t epoch = rc_atomic_u32_load(&rc_sched.epoch, RC_MEMORY_ORDER_SEQ_CST);

    (void)rc_atomic_u32_fetch_add(&rc_sched.sleepers, 1, RC_MEMORY_ORDER_SEQ_CST);
    if (is_waiter) {
        (void)rc_atomic_u32_fetch_add(&rc_sched.waiters, 1, RC_MEMORY_ORDER_SEQ_CST);
    }

    if (!done(ctx) && !rc_scheduler_has_queued()) {
        (void)rc_futex_wait(&rc_sched.epoch, epoch, RC_FUTEX_FOREVER);
    }

    if (is_waiter) {
        (void)rc_atomic_u32_fetch_sub(&rc_sched.waiters, 1, RC_MEMORY_ORDER_SEQ_CST);
    }

    (void)rc_atomic_u32_fetch_sub(&rc_sched.sleepers, 1, RC_MEMORY_ORDER_SEQ_CST);
}


// Run the tasks pick takes until done says waiting is over, sleeping when it takes none.
static void rc_scheduler_wait_until(rc_scheduler_test *done, rc_scheduler_pick *pick, const void *ctx)
{
    bool slept = false;

    while (!done(ctx)) {
        if (!rc_scheduler_run_one(pick, ctx)) {
            rc_scheduler_sleep(done, ctx, true);
            slept = true;
        }
    }

    // The wake that ended a sleep may have been meant for a task this thread is leaving behind
    if (slept && rc_scheduler_has_queued()) {
        rc_scheduler_wake_for_work();
    }
}


// ---- workers ----

static bool rc_scheduler_is_stopping(const void *ctx)
{
    (void)ctx;
    return rc_atomic_bool_load(&rc_sched.is_stopping, RC_MEMORY_ORDER_SEQ_CST);
}


// What each worker runs: tasks, oldest first, until the scheduler stops.
static void rc_scheduler_work(void *ctx)
{
    (void)ctx;
    rc_scheduler_thread_scratch = rc_scheduler_borrow_scratch();
    while (!rc_scheduler_is_stopping(NULL)) {
        if (!rc_scheduler_run_one(rc_scheduler_take_oldest, NULL)) {
            rc_scheduler_sleep(rc_scheduler_is_stopping, NULL, false);
        }
    }

    rc_scheduler_return_scratch(rc_scheduler_thread_scratch);
    rc_scheduler_thread_scratch = NULL;
}


// How many workers rc_scheduler_desc.threads asks for.
static uint32_t rc_scheduler_threads_for(uint32_t threads)
{
    if (threads == RC_SCHEDULER_NO_THREADS) {
        return 0;
    }

    return threads != 0 ? threads : rc_thread_hardware_concurrency() - 1;
}


// Start the workers, returning whether every one started.
static bool rc_scheduler_start_workers(void)
{
    uint32_t started = 0;

    for (uint32_t i = 0; i < rc_sched.workers.num; i++) {
        rc_thread worker = rc_thread_make(rc_scheduler_work, NULL);

        rc_span_thread_set(rc_sched.workers, i, worker);
        started += rc_thread_is_valid(worker) ? 1u : 0u;
    }

    return started == rc_sched.workers.num;
}


static void rc_scheduler_join_workers(void)
{
    for (uint32_t i = 0; i < rc_sched.workers.num; i++) {
        rc_thread *worker = rc_span_thread_at(rc_sched.workers, i);

        if (rc_thread_is_valid(*worker)) {
            rc_thread_join(worker);
        }
    }
}


// ---- the scheduler ----

// slots, or the default for 0, clamped to what the first chunk may hold.
static uint32_t rc_scheduler_first_slots(uint32_t slots)
{
    uint32_t wanted = slots != 0 ? slots : RC_SCHEDULER_DEFAULT_SLOTS;

    if (wanted < RC_SCHEDULER_FEWEST_SLOTS) {
        return RC_SCHEDULER_FEWEST_SLOTS;
    }

    return wanted < RC_SCHEDULER_MAX_SLOTS ? wanted : RC_SCHEDULER_MAX_SLOTS;
}


// The log2 of the first chunk's size, for a table that starts with room for slots.
static uint32_t rc_scheduler_chunk_shift_for(uint32_t slots)
{
    return 32 - rc_clz_u32(rc_scheduler_first_slots(slots) - 1);
}


// Count one more init, and return the first generation of its slots.
static uint64_t rc_scheduler_next_gen_base(void)
{
    rc_scheduler_inits++;
    return (uint64_t)rc_scheduler_inits << RC_SCHEDULER_INIT_SHIFT;
}


static void rc_scheduler_set_up(const rc_scheduler_desc *desc, rc_arena *arena)
{
    uint32_t threads = rc_scheduler_threads_for(desc->threads);

    rc_sched = (rc_scheduler) {
        .arena = arena,
        .workers = rc_span_thread_make_zero(threads, arena),
        .chunk_shift = rc_scheduler_chunk_shift_for(desc->slots),
        .gen_base = rc_scheduler_next_gen_base(),
        .is_running = true,
        .free_head = RC_INDEX_NONE,
        .queue_head = RC_INDEX_NONE,
        .queue_tail = RC_INDEX_NONE
    };

    // Nothing else is running yet, so the lock needs no taking
    rc_scheduler_locked_grow();
}


bool rc_scheduler_init(const rc_scheduler_desc *desc, rc_arena *arena)
{
    RC_ASSERT(desc);
    RC_ASSERT(arena);
    RC_ASSERT(!rc_sched.is_running);

    rc_scheduler_set_up(desc, arena);
    return rc_scheduler_start_workers();
}


static bool rc_scheduler_is_idle(const void *ctx)
{
    (void)ctx;
    return rc_atomic_u32_load(&rc_sched.pending, RC_MEMORY_ORDER_SEQ_CST) == 0;
}


void rc_scheduler_deinit(void)
{
    RC_ASSERT(rc_sched.is_running);
    RC_ASSERT(!rc_scheduler_thread_scratch);

    rc_scheduler_wait_until(rc_scheduler_is_idle, rc_scheduler_take_oldest, NULL);

    // Nothing is pending, so the workers have nothing left to run
    rc_atomic_bool_store(&rc_sched.is_stopping, true, RC_MEMORY_ORDER_SEQ_CST);
    rc_scheduler_tick();
    rc_futex_wake_all(&rc_sched.epoch);
    rc_scheduler_join_workers();
    rc_scheduler_release_scratch();
    rc_sched = (rc_scheduler) {0};
}


bool rc_scheduler_help(void)
{
    RC_ASSERT(rc_sched.is_running);

    return rc_scheduler_run_one(rc_scheduler_take_oldest, NULL);
}


// ---- tasks and futures ----

// Put fn(ctx) in a free slot, and queue it.
static rc_future rc_scheduler_start_task(rc_task_fn *fn, void *ctx)
{
    uint32_t index = rc_scheduler_take_slot();
    rc_task_slot *slot = rc_task_slot_at(index);
    uint64_t gen = rc_atomic_u64_fetch_add(&slot->gen, 1, RC_MEMORY_ORDER_RELAXED) + 1;

    slot->fn = fn;
    slot->ctx = ctx;
    (void)rc_atomic_u32_fetch_add(&rc_sched.pending, 1, RC_MEMORY_ORDER_RELAXED);
    rc_scheduler_push(index);
    return (rc_future) {.gen_ = gen, .index_ = index};
}


rc_future rc_task_run(rc_task_fn *fn, void *ctx, rc_arena *arena)
{
    RC_ASSERT(fn);
    RC_ASSERT(arena);
    RC_ASSERT(rc_sched.is_running);

    return rc_scheduler_start_task(fn, ctx);
}


bool rc_future_is_ready(rc_future f)
{
    if (f.gen_ == 0 || !rc_sched.is_running) {
        return true;
    }

    return rc_scheduler_gen_at(f.index_) != f.gen_;
}


static bool rc_scheduler_is_future_ready(const void *ctx)
{
    return rc_future_is_ready(*(const rc_future *)ctx);
}


void rc_future_wait(rc_future f)
{
    rc_scheduler_wait_until(rc_scheduler_is_future_ready, rc_scheduler_take_for, &f);
}


rc_arena *rc_task_scratch(void)
{
    RC_ASSERT(rc_scheduler_thread_scratch);

    return &rc_scheduler_thread_scratch->arena;
}
