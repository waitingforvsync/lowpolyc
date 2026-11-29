// thread/scheduler.h
//
// Tasks, their futures, and the one scheduler that runs them. A task is a function and a context,
// run on one of the scheduler's worker threads, or by a thread that waits for it or helps. Its
// future says when it has finished.
//
// A future is a small value: copy it, keep it, read it as often as you like, and never release it.
// It names a slot in the scheduler's table and a 64-bit generation, which no slot reaches twice,
// even across rc_scheduler_deinit and a later init. So once its task has finished, every copy of a
// future reads as ready for good. {0} is always ready.
//
// Starting a task never runs another or waits, so it is fine with any lock held. Waiting is the
// opposite: rc_future_wait, rc_scheduler_help and rc_scheduler_deinit run other tasks on the
// calling thread, so never call them holding a lock a task might take. A thread waiting with
// nothing to run sleeps, apart from a page's main thread on wasm, which spins. With no workers, as
// on wasm without threads, tasks run only on threads that wait, help or deinit.
//
// Workers, and threads that help, take the task that has been waiting to run the longest. A thread
// waiting for a future runs that future's task first if nobody has started it, and otherwise the
// newest task, which is most likely one its own task started. Tasks run inside a wait are stacked
// on the task waiting, so a task should wait only for tasks it started, directly or through those,
// and for futures that are ready already. Waiting for anything else, a sibling say, can leave a
// task stuck beneath one that is waiting for it.
//
// Each task is given an arena, for what it needs kept while it is pending. Nothing needs any yet,
// but the arena must outlive the task all the same: no reset, release or restore to an earlier
// mark while it is pending. Only the thread starting a task allocates from its arena, so a plain
// rc_arena serves any number of tasks from one thread; threads sharing one need an rc_arena_ts,
// locked around the call. A task's context must outlive it too.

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

// Run the task that has been waiting to run the longest, returning false if none is waiting.
bool rc_scheduler_help(void);

// ---- tasks and futures ----

// A task that has been started: ready once it has finished.
typedef struct rc_future {
    uint64_t gen_;     // its slot's generation while it was pending there; odd, or 0 for {0}
    uint32_t index_;   // its slot in the scheduler's table
} rc_future;

#define RC_ARRAY_TYPE rc_future
#define RC_ARRAY_NAME future
#include "richc/array.template.h"   // rc_view_future, rc_span_future, rc_array_future

// What a task runs.
typedef void rc_task_fn(void *ctx);

// Start fn(ctx), returning its future at once. The scheduler must be set up.
rc_future rc_task_run(rc_task_fn *fn, void *ctx, rc_arena *arena);

// Whether f's task has finished. Every future is ready while the scheduler is not set up.
bool rc_future_is_ready(rc_future f);

// Wait for f's task to finish, running other tasks meanwhile.
void rc_future_wait(rc_future f);

// The arena for the running task's temporary allocations, which goes back to where it was once the
// task returns. Only for calling from a task.
rc_arena *rc_task_scratch(void);

#endif // RC_THREAD_SCHEDULER_H_
