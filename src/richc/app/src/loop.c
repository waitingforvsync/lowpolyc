// loop.c
//
// The frame loop: input passed to its callbacks, when frames are due, and the resize, updates and
// render each one runs.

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


// The kinds of callback some events share.
typedef void rc_app_loop_key_fn(void *user, rc_scancode scancode, rc_key key, uint8_t modifiers);
typedef void rc_app_loop_button_fn(void *user, rc_mouse_button button, rc_vec2i position, uint8_t modifiers);
typedef void rc_app_loop_plain_fn(void *user);

// Pass a key event to the callback for its type, if there is one. True if there was.
static bool rc_app_loop_key(const rc_app_desc *d, const rc_app_event *e)
{
    rc_app_loop_key_fn *callback = NULL;

    switch ((rc_app_event_type)e->type) {
        case RC_APP_EVENT_TYPE_KEY_DOWN:
            callback = d->key_down;
            break;
        case RC_APP_EVENT_TYPE_KEY_UP:
            callback = d->key_up;
            break;
        case RC_APP_EVENT_TYPE_KEY_REPEAT:
            callback = d->key_repeat;
            break;
        default:
            RC_UNREACHABLE();
    }

    if (callback) {
        callback(d->user, (rc_scancode)e->scancode, (rc_key)e->key, e->modifiers);
    }

    return callback != NULL;
}


// Pass a mouse button event to the callback for its type, if there is one. True if there was.
static bool rc_app_loop_mouse_button(const rc_app_desc *d, const rc_app_event *e)
{
    rc_app_loop_button_fn *callback = e->type == RC_APP_EVENT_TYPE_MOUSE_DOWN ? d->mouse_down : d->mouse_up;

    if (callback) {
        callback(d->user, (rc_mouse_button)e->button, e->position, e->modifiers);
    }

    return callback != NULL;
}


// The callback, taking only user, for an event that carries nothing else, or NULL if there is none.
static rc_app_loop_plain_fn *rc_app_loop_plain_callback(const rc_app_desc *d, rc_app_event_type type)
{
    switch (type) {
        case RC_APP_EVENT_TYPE_MOUSE_ENTER:
            return d->mouse_enter;
        case RC_APP_EVENT_TYPE_MOUSE_LEAVE:
            return d->mouse_leave;
        case RC_APP_EVENT_TYPE_FOCUS_GAINED:
            return d->focus_gained;
        case RC_APP_EVENT_TYPE_FOCUS_LOST:
            return d->focus_lost;
        case RC_APP_EVENT_TYPE_SHOWN:
            return d->shown;
        case RC_APP_EVENT_TYPE_HIDDEN:
            return d->hidden;
        default:
            RC_UNREACHABLE();
    }
}


// Pass event to the callback for its type, if there is one. True if there was.
static bool rc_app_loop_dispatch(const rc_app_desc *d, const rc_app_event *e)
{
    switch ((rc_app_event_type)e->type) {
        case RC_APP_EVENT_TYPE_KEY_DOWN:
        case RC_APP_EVENT_TYPE_KEY_UP:
        case RC_APP_EVENT_TYPE_KEY_REPEAT:
            return rc_app_loop_key(d, e);

        case RC_APP_EVENT_TYPE_CHAR:
            if (d->char_typed) {
                d->char_typed(d->user, e->codepoint, e->modifiers);
            }

            return d->char_typed != NULL;

        case RC_APP_EVENT_TYPE_MOUSE_DOWN:
        case RC_APP_EVENT_TYPE_MOUSE_UP:
            return rc_app_loop_mouse_button(d, e);

        case RC_APP_EVENT_TYPE_MOUSE_MOVE:
            if (d->mouse_move) {
                d->mouse_move(d->user, e->position, e->modifiers);
            }

            return d->mouse_move != NULL;

        case RC_APP_EVENT_TYPE_MOUSE_WHEEL:
            if (d->mouse_wheel) {
                d->mouse_wheel(d->user, e->wheel, e->modifiers);
            }

            return d->mouse_wheel != NULL;

        default: {
            rc_app_loop_plain_fn *callback = rc_app_loop_plain_callback(d, (rc_app_event_type)e->type);

            if (callback) {
                callback(d->user);
            }

            return callback != NULL;
        }
    }
}


// Whether an event of type needs a render, heard saying whether the app had a callback for it.
// Input the app has no callback for changes nothing it draws: an idle app stays idle as the mouse
// passes over it. Being shown always needs one, and a hidden window draws nothing.
static bool rc_app_loop_needs_render(uint8_t type, bool heard)
{
    if (type == RC_APP_EVENT_TYPE_SHOWN) {
        return true;
    }

    return heard && type != RC_APP_EVENT_TYPE_HIDDEN;
}


void rc_app_loop_event(rc_app_loop *loop, const rc_app_event *event)
{
    if (loop->quit) {
        return;
    }

    bool heard = rc_app_loop_dispatch(&loop->desc, event);

    if (rc_app_loop_needs_render(event->type, heard)) {
        loop->redraw = true;
    }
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


bool rc_app_loop_is_frame_due(const rc_app_loop *loop)
{
    if (loop->quit) {
        return false;
    }

    return !loop->started || loop->redraw || loop->next == RC_APP_NEXT_REFRESH;
}


// Run one update covering elapsed, keeping what it says comes next. With no update callback, the
// app renders at every refresh.
static void rc_app_loop_update(rc_app_loop *loop, uint64_t elapsed)
{
    rc_app_next next = loop->desc.update ? loop->desc.update(loop->desc.user, elapsed) : RC_APP_NEXT_REFRESH;

    RC_ASSERT(next == RC_APP_NEXT_REFRESH || next == RC_APP_NEXT_EVENT);
    loop->next = (uint8_t)next;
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


// The updates of a frame at now, as rc_app_desc's update_interval says, covering the time since
// the last frame, cut to RC_APP_MAX_CATCH_UP. Returns render's fraction, which in lockstep is
// always 1.
static float rc_app_loop_update_frame(rc_app_loop *loop, uint64_t now)
{
    uint64_t since = now - loop->last_frame;
    uint64_t elapsed = since < RC_APP_MAX_CATCH_UP ? since : RC_APP_MAX_CATCH_UP;

    if (loop->desc.update_interval == 0) {
        rc_app_loop_update(loop, elapsed);
        return 1.0f;
    }

    return rc_app_loop_update_fixed(loop, elapsed);
}


// The one update of the first frame, or the first after a sleep, so render never sees state no
// update has set and the time asleep is never updated: 0 in lockstep, and one step at fixed steps,
// starting the steps over. Returns render's fraction.
static float rc_app_loop_update_first(rc_app_loop *loop)
{
    uint64_t interval = loop->desc.update_interval;

    loop->unstepped = 0;
    rc_app_loop_update(loop, interval);
    return interval == 0 ? 1.0f : 0.0f;
}


// Give resize the window's size, if it is new or the frame is the first.
static void rc_app_loop_resize(rc_app_loop *loop, rc_vec2i size)
{
    if (loop->started && rc_vec2i_is_equal(size, loop->size)) {
        return;
    }

    loop->size = size;
    if (loop->desc.resize) {
        loop->desc.resize(loop->desc.user, size);
    }
}


void rc_app_loop_frame(rc_app_loop *loop, uint64_t now, rc_vec2i size)
{
    if (loop->quit) {
        return;
    }

    rc_app_loop_resize(loop, size);
    if (loop->quit) {
        return;
    }

    bool starting = !loop->started || loop->next == RC_APP_NEXT_EVENT;
    float fraction = starting ? rc_app_loop_update_first(loop) : rc_app_loop_update_frame(loop, now);

    loop->started = true;
    loop->last_frame = now;
    loop->redraw = false;
    if (loop->quit) {
        return;
    }

    if (loop->desc.render) {
        loop->desc.render(loop->desc.user, size, fraction);
    }
}
