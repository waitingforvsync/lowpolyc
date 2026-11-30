// thread/scheduler.h
//
// Tasks, their futures, and the one scheduler that runs them. A task is a function and a context,
// run on one of the scheduler's worker threads, or by a thread that waits for it or helps. Its
// future says when it has finished. A task can return a value too, through a typed future that
// richc/thread/future.template.h makes for its type.
//
// A future is a small value: copy it, keep it, read it as often as you like, and never release it.
// It names a slot in the scheduler's table and a 64-bit generation, and, for a typed future, where
// its result is. Generations only ever go up, even across rc_scheduler_deinit and a later init, so
// once its task has finished, every copy of a future reads as ready for good. {0} is always ready.
//
// A task is pending from when it is started until it finishes, and ready to run once everything it
// comes after has finished; a future is ready once its task has finished.
//
// Starting a task never runs another or waits, so it is fine with any lock held. Waiting is the
// opposite: rc_future_wait, rc_scheduler_help and rc_scheduler_deinit run other tasks on the
// calling thread, so never call them holding a lock a task might take. A thread waiting with
// nothing to run sleeps, apart from a page's main thread on wasm, which spins. Idle workers look
// for work for a moment before they sleep. With no workers, as on wasm without threads, tasks run
// only on threads that wait, help or deinit.
//
// A task can be started after others, which makes any graph of tasks without cycles: it is ready
// to run once every one of them has finished. Each task is given an arena, which holds a link for
// each future it comes after that had not finished, so the arena must outlive the task: no reset,
// release or restore to an earlier mark while it is pending. Only the thread starting a task
// allocates from its arena, so a plain rc_arena serves any number of tasks from one thread;
// threads sharing one need an rc_arena_ts, locked around the call. rc_task_run keeps nothing in
// it, but takes one all the same, so that every start reads alike. A task's context must outlive
// it too.
//
// Workers, and threads that help, take the task that has been ready to run the longest. A thread
// waiting for a future runs that future's task first, if it is ready to run and nobody has begun
// it, and otherwise the newest task ready to run, which is most likely one its own task started.
// So a wait for a task that is itself waiting for old ones may run a good deal of newer work
// first. Tasks run inside a wait are stacked on the task waiting, which can never finish while one
// above it waits for it. So a task should wait only for futures that are ready already, such as
// those of the tasks it came after, and for tasks it started, directly or through those, that come
// after nothing but more of the same. Waiting for anything else, a sibling or a task that comes
// after one, can leave a task stuck beneath one waiting for it.

#ifndef RC_THREAD_SCHEDULER_H_
#define RC_THREAD_SCHEDULER_H_

#include "richc/arena.h"

// ---- the scheduler ----

// For rc_scheduler_desc.threads: no workers at all.
#define RC_SCHEDULER_NO_THREADS UINT32_MAX

enum {
    RC_SCHEDULER_MAX_SLOTS = 1 << 26   // tasks that can be pending at once
};

// How to set the scheduler up. Zero fields mean the default.
typedef struct rc_scheduler_desc {
    uint32_t threads;   // workers; 0: one fewer than the hardware's threads
    uint32_t slots;     // tasks pending at once before the table grows; 0: 4096
} rc_scheduler_desc;

// Set the scheduler up and start its workers, which count against RC_THREAD_MAX and, on wasm, the
// pool of 16 that every thread shares. arena holds the table, and is the scheduler's alone until
// rc_scheduler_deinit. The table starts with slots rounded up to a power of two, and at least 16,
// and grows to RC_SCHEDULER_MAX_SLOTS, past which starting a task panics. Returns false if not
// every worker would start, and runs with those that did.
bool rc_scheduler_init(const rc_scheduler_desc *desc, rc_arena *arena);

// Run every task started, on this thread and the workers, then stop the workers. No thread but the
// workers may be using the scheduler meanwhile, and it is not for calling from a task.
void rc_scheduler_deinit(void);

// Run the task that has been ready to run the longest, returning false if none is.
bool rc_scheduler_help(void);

// ---- tasks and futures ----

// A task that has been started: ready once it has finished.
typedef struct rc_future {
    uint64_t gen_;     // its slot's generation while it was pending there; odd, or 0 for {0}
    void *value_;      // where its result goes, for a task with one, in the arena it was given
    uint32_t index_;   // its slot in the scheduler's table
} rc_future;

#define RC_ARRAY_TYPE rc_future
#define RC_ARRAY_NAME future
#include "richc/array.template.h"   // rc_view_future, rc_span_future, rc_array_future

// A view of the futures listed, one or more, for passing straight as an after list, in a
// function. The list lasts only as long as the block it is made in, so one made in the body of an
// if or a loop is gone after it. The futures are named twice but worked out once, as the second
// time they are only measured.
#define RC_FUTURES(...) \
    ((rc_view_future) { \
        .data = (const rc_future[]) {__VA_ARGS__}, \
        .num = RC_COUNT(((rc_future[]) {__VA_ARGS__})) \
    })

// What a task runs.
typedef void rc_task_fn(void *ctx);

// Start fn(ctx), returning its future at once. The scheduler must be set up.
rc_future rc_task_run(rc_task_fn *fn, void *ctx, rc_arena *arena);

// Start fn(ctx) to run once after's task has finished, returning its future at once. after may be
// ready already, or {0}. The scheduler must be set up.
rc_future rc_task_run_after(rc_task_fn *fn, void *ctx, rc_future after, rc_arena *arena);

// Start fn(ctx) to run once every one of after's tasks has finished, returning its future at once.
// after, which is read only during the call, may be empty, and may hold up to UINT32_MAX - 1
// futures, the same one more than once, and any that are ready already.
// The scheduler must be set up.
rc_future rc_task_run_after_multiple(rc_task_fn *fn, void *ctx, rc_view_future after, rc_arena *arena);

// Whether f's task has finished. Every future is ready while the scheduler is not set up.
bool rc_future_is_ready(rc_future f);

// Wait for f's task to finish, running other tasks meanwhile.
void rc_future_wait(rc_future f);

// The arena for the running task's temporary allocations, which goes back to where it was once the
// task returns. Only for calling from a task, and never to reset, or restore to a mark from before
// the task began, as the tasks beneath it, which it runs on top of, keep their allocations there.
rc_arena *rc_task_scratch(void);

// ---- parallel for ----

enum {
    RC_SCHEDULER_MAX_PIECES = 1 << 16   // the most pieces a parallel for splits its range into
};

// What a parallel for runs on each piece of its range: the elements [begin, end). Each piece is a
// task, so it may use rc_task_scratch, and waits by the same rule as any task.
typedef void rc_task_range_fn(void *ctx, uint32_t begin, uint32_t end);

// Run fn over [0, count), split evenly into pieces of at least grain elements and fewer than twice
// that (or one of them all, if there are fewer), or with grain 0, into a few for each worker and
// one more thread, and never more than RC_SCHEDULER_MAX_PIECES. Returns at once with a future that
// is ready once every piece has run, on any thread, side by side and in any order; with count 0,
// that is {0}. arena holds the range, and it and ctx must outlive the parallel for. A task may wait
// for a parallel for it started. The scheduler must be set up.
rc_future rc_task_parallel_for(rc_task_range_fn *fn, void *ctx, uint32_t count, uint32_t grain, rc_arena *arena);

// Like rc_task_parallel_for, but only once every one of after's tasks has finished, which its
// future waits for even when count is 0. So waiting for it is waiting for after too.
rc_future rc_task_parallel_for_after(rc_task_range_fn *fn, void *ctx, uint32_t count, uint32_t grain, rc_view_future after,
                                     rc_arena *arena);

// ---- for future.template.h ----

// Start fn(ctx) once every one of after's tasks has finished, as rc_task_run_after_multiple does,
// for a task that stores its result at value, which its future carries.
rc_future rc_task_run_typed_(rc_task_fn *fn, void *ctx, void *value, rc_view_future after, rc_arena *arena);

#endif // RC_THREAD_SCHEDULER_H_
