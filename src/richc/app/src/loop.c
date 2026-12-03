// loop.c
//
// The frame loop's timing: when frames are due, and the updates and render each one runs.

#include "loop.h"

rc_app_loop rc_app_loop_make(const rc_app_desc *desc)
{
    RC_ASSERT(desc);
    return (rc_app_loop) {.desc = *desc};
}


void rc_app_loop_init(rc_app_loop *loop)
{
    if (loop->desc.init) {
        loop->desc.init(loop->desc.user);
    }
}


void rc_app_loop_deinit(rc_app_loop *loop)
{
    if (loop->desc.deinit) {
        loop->desc.deinit(loop->desc.user);
    }
}


void rc_app_loop_event(rc_app_loop *loop, const rc_app_event *event)
{
    if (loop->quit) {
        return;
    }

    if (loop->desc.event) {
        loop->desc.event(loop->desc.user, event);
    }

    loop->redraw = true;
}


void rc_app_loop_redraw(rc_app_loop *loop)
{
    loop->redraw = true;
}


void rc_app_loop_quit(rc_app_loop *loop, int32_t status)
{
    // The first quit's status stands
    if (!loop->quit) {
        loop->quit = true;
        loop->status = status;
    }
}


uint64_t rc_app_loop_wait(const rc_app_loop *loop, uint64_t now)
{
    if (loop->quit) {
        return RC_APP_UNTIL_EVENT;
    }

    if (!loop->started || loop->redraw) {
        return 0;
    }

    if (loop->sleep == RC_APP_UNTIL_EVENT) {
        return RC_APP_UNTIL_EVENT;
    }

    uint64_t asleep = now - loop->last_frame;

    return asleep >= loop->sleep ? 0 : loop->sleep - asleep;
}


// The time the updates of a frame at now cover: the time since the last frame, cut to
// RC_APP_MAX_CATCH_UP beyond the sleep the last update asked for.
static uint64_t rc_app_loop_elapsed(const rc_app_loop *loop, uint64_t now)
{
    uint64_t elapsed = now - loop->last_frame;
    uint64_t asked = loop->sleep == RC_APP_UNTIL_EVENT ? 0 : loop->sleep;
    uint64_t limit = asked > UINT64_MAX - RC_APP_MAX_CATCH_UP ? UINT64_MAX : asked + RC_APP_MAX_CATCH_UP;

    return elapsed < limit ? elapsed : limit;
}


// Run one update covering elapsed, keeping how long it says the app can sleep. With no update
// callback, the app renders at every refresh.
static void rc_app_loop_update(rc_app_loop *loop, uint64_t elapsed)
{
    loop->sleep = loop->desc.update ? loop->desc.update(loop->desc.user, elapsed) : 0;
}


// The lockstep update of a frame covering elapsed, and render's fraction, which is always 1.
static float rc_app_loop_update_lockstep(rc_app_loop *loop, uint64_t elapsed)
{
    rc_app_loop_update(loop, elapsed);
    return 1.0f;
}


// The fixed steps due by a frame that adds elapsed to the time not yet stepped, stopping if the
// app quits. Returns render's fraction: the time left over, over the interval.
static float rc_app_loop_update_fixed(rc_app_loop *loop, uint64_t elapsed)
{
    uint64_t interval = loop->desc.update_interval;

    loop->unstepped += elapsed;
    while (loop->unstepped >= interval && !loop->quit) {
        rc_app_loop_update(loop, interval);
        loop->unstepped -= interval;
    }

    return (float)loop->unstepped / (float)interval;
}


// The updates of a frame at now, as rc_app_desc's update_interval says. Returns render's fraction.
static float rc_app_loop_update_frame(rc_app_loop *loop, uint64_t now)
{
    uint64_t elapsed = rc_app_loop_elapsed(loop, now);

    if (loop->desc.update_interval == 0) {
        return rc_app_loop_update_lockstep(loop, elapsed);
    }

    return rc_app_loop_update_fixed(loop, elapsed);
}


// The first frame's one update, so render never sees state no update has set: 0 in lockstep, and
// one step at fixed steps. Returns render's fraction.
static float rc_app_loop_update_first(rc_app_loop *loop)
{
    uint64_t interval = loop->desc.update_interval;

    rc_app_loop_update(loop, interval);
    return interval == 0 ? 1.0f : 0.0f;
}


void rc_app_loop_frame(rc_app_loop *loop, uint64_t now)
{
    if (loop->quit) {
        return;
    }

    float fraction = loop->started ? rc_app_loop_update_frame(loop, now) : rc_app_loop_update_first(loop);

    loop->started = true;
    loop->last_frame = now;
    loop->redraw = false;
    if (loop->quit) {
        return;
    }

    if (loop->desc.render) {
        loop->desc.render(loop->desc.user, fraction);
    }
}
