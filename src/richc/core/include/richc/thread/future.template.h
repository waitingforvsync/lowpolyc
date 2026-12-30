// thread/future.template.h
//
// Template for a typed future: the future of a task that returns a value, whose value get returns,
// waiting for the task first if it has not finished.
//
//   RC_FUTURE_TYPE  the result type (required): any complete type a function can return, so not an
//                   array, unqualified
//   RC_FUTURE_NAME  the name suffix; defaults to RC_FUTURE_TYPE, which must then be one identifier.
//                   A macro is expanded first, so bool, a macro for _Bool, needs another name
//
// This makes rc_future_<name>, an rc_future with a type to it, and rc_view_future_<name>,
// rc_span_future_<name> and rc_array_future_<name>. A task returning <type> is an
// rc_task_<name>_fn, and starts with rc_task_<name>_run, _run_after or _run_after_multiple, which
// take the same arguments as the untyped calls in scheduler.h. The result goes in the arena given,
// which must outlive the future's last get as well as the task. get copies the result out, as
// often as you like, from any copy of the future.
//
// The untyped half of a typed future, any, is what a task comes after: rc_task_run_after takes
// f.any, RC_FUTURES takes a list of them, and rc_future_<name>_view_any gives a whole view of typed
// futures as untyped ones, in the same memory. Futures of any types mix in one list.

// ---- shared by every instantiation ----

#ifndef RC_THREAD_FUTURE_TEMPLATE_H_
#define RC_THREAD_FUTURE_TEMPLATE_H_

#include "richc/thread/scheduler.h"

#endif // RC_THREAD_FUTURE_TEMPLATE_H_

// ---- per-type names ----

// The fallback type keeps IntelliSense happy when it parses this file on its own
#ifndef RC_FUTURE_TYPE
#  define RC_FUTURE_TYPE int
#  error "RC_FUTURE_TYPE must be defined before including richc/thread/future.template.h"
#endif

#ifndef RC_FUTURE_NAME
#  define RC_FUTURE_NAME RC_FUTURE_TYPE
#endif

#define RC_FUTURE_ RC_CONCAT(rc_future_, RC_FUTURE_NAME)
#define RC_FUTURE_VALUE_ RC_CONCAT(RC_FUTURE_, _value_)
#define RC_FUTURE_TASK_ RC_CONCAT(RC_FUTURE_, _task_)
#define RC_FUTURE_RUN_TASK_ RC_CONCAT(RC_FUTURE_, _run_task_)
#define RC_FUTURE_START_ RC_CONCAT(RC_FUTURE_, _start_)
#define RC_FUTURE_IS_READY_ RC_CONCAT(RC_FUTURE_, _is_ready)
#define RC_FUTURE_GET_ RC_CONCAT(RC_FUTURE_, _get)
#define RC_FUTURE_VIEW_ANY_ RC_CONCAT(RC_FUTURE_, _view_any)
#define RC_FUTURE_VIEW_ RC_CONCAT(rc_view_future_, RC_FUTURE_NAME)

#define RC_TASK_ RC_CONCAT(rc_task_, RC_FUTURE_NAME)
#define RC_TASK_FN_ RC_CONCAT(RC_TASK_, _fn)
#define RC_TASK_RUN_ RC_CONCAT(RC_TASK_, _run)
#define RC_TASK_RUN_AFTER_ RC_CONCAT(RC_TASK_, _run_after)
#define RC_TASK_RUN_AFTER_MULTIPLE_ RC_CONCAT(RC_TASK_, _run_after_multiple)

// ---- types ----

// The result type under a name of its own, which no parameter can hide and a pointer type's const
// cannot stray from.
typedef RC_FUTURE_TYPE RC_FUTURE_VALUE_;

// What a task returning RC_FUTURE_TYPE runs.
typedef RC_FUTURE_VALUE_ RC_TASK_FN_(void *ctx);

// The future of a task returning RC_FUTURE_TYPE.
typedef struct RC_FUTURE_ {
    rc_future any;   // the untyped future, for starting tasks after this one
} RC_FUTURE_;

// A typed task as the scheduler runs it, in the arena it was given: its function and context, and
// room for its result.
typedef struct RC_FUTURE_TASK_ {
    RC_TASK_FN_ *fn;
    void *ctx;
    RC_FUTURE_VALUE_ value;
} RC_FUTURE_TASK_;

#define RC_ARRAY_TYPE RC_FUTURE_
#define RC_ARRAY_NAME RC_CONCAT(future_, RC_FUTURE_NAME)
#include "richc/array.template.h"

// A view of typed futures is read as one of untyped ones, in place
RC_STATIC_ASSERT(sizeof(RC_FUTURE_) == sizeof(rc_future));

// The task, result and all, is one arena allocation
RC_STATIC_ASSERT(sizeof(RC_FUTURE_TASK_) <= UINT32_MAX);
RC_STATIC_ASSERT(alignof(RC_FUTURE_TASK_) <= RC_ARENA_MAX_ALIGN);

// ---- functions ----

// What the scheduler runs for a typed task: its function, with the result kept.
static inline void RC_FUTURE_RUN_TASK_(void *ctx)
{
    RC_FUTURE_TASK_ *task = ctx;

    task->value = task->fn(task->ctx);
}

// Start fn(ctx) once every one of after's tasks has finished,
// with the task and its result in arena.
static inline RC_FUTURE_ RC_FUTURE_START_(RC_TASK_FN_ *fn, void *ctx, rc_view_future after, rc_arena *arena)
{
    RC_FUTURE_TASK_ *task = rc_arena_alloc_aligned(arena, (uint32_t)sizeof(RC_FUTURE_TASK_), (uint32_t)alignof(RC_FUTURE_TASK_));

    *task = (RC_FUTURE_TASK_) {.fn = fn, .ctx = ctx};
    return (RC_FUTURE_) {.any = rc_task_run_typed_(RC_FUTURE_RUN_TASK_, task, &task->value, after, arena)};
}

// Start fn(ctx), returning its future at once. The scheduler must be set up.
static inline RC_FUTURE_ RC_TASK_RUN_(RC_TASK_FN_ *fn, void *ctx, rc_arena *arena)
{
    return RC_FUTURE_START_(fn, ctx, (rc_view_future) {0}, arena);
}

// Start fn(ctx) to run once after's task has finished, returning its future at once. The scheduler
// must be set up.
static inline RC_FUTURE_ RC_TASK_RUN_AFTER_(RC_TASK_FN_ *fn, void *ctx, rc_future after, rc_arena *arena)
{
    return RC_FUTURE_START_(fn, ctx, rc_view_future_from_ptr(&after, 1), arena);
}

// Start fn(ctx) to run once every one of after's tasks has finished, returning its future at once.
// The scheduler must be set up.
static inline RC_FUTURE_ RC_TASK_RUN_AFTER_MULTIPLE_(RC_TASK_FN_ *fn, void *ctx, rc_view_future after, rc_arena *arena)
{
    return RC_FUTURE_START_(fn, ctx, after, arena);
}

// Whether f's task has finished, so that get would not wait. {0} is ready, but has no result.
static inline bool RC_FUTURE_IS_READY_(RC_FUTURE_ f)
{
    return rc_future_is_ready(f.any);
}

// f's task's result, waiting for it to finish first if it has not, and running other tasks
// meanwhile. f must come from a run call, not be zeroed.
static inline RC_FUTURE_VALUE_ RC_FUTURE_GET_(RC_FUTURE_ f)
{
    RC_ASSERT(f.any.value_);

    rc_future_wait(f.any);
    return *(const RC_FUTURE_VALUE_ *)f.any.value_;
}

// futures as untyped futures, in the same memory, for a task to come after. Each element is a
// struct whose only member is an rc_future, of the same size, so the untyped view steps from one
// to the next just as the typed one does.
static inline rc_view_future RC_FUTURE_VIEW_ANY_(RC_FUTURE_VIEW_ futures)
{
    return rc_view_future_from_ptr((const rc_future *)futures.data, futures.num);
}

// ---- cleanup ----

#undef RC_FUTURE_
#undef RC_FUTURE_VALUE_
#undef RC_FUTURE_TASK_
#undef RC_FUTURE_RUN_TASK_
#undef RC_FUTURE_START_
#undef RC_FUTURE_IS_READY_
#undef RC_FUTURE_GET_
#undef RC_FUTURE_VIEW_ANY_
#undef RC_FUTURE_VIEW_

#undef RC_TASK_
#undef RC_TASK_FN_
#undef RC_TASK_RUN_
#undef RC_TASK_RUN_AFTER_
#undef RC_TASK_RUN_AFTER_MULTIPLE_

#undef RC_FUTURE_NAME
#undef RC_FUTURE_TYPE
