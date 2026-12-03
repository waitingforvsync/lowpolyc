// loop.h
//
// Private to richc_app: the frame loop's timing, which every platform shares. The platform passes
// on the events it sees and says when the window needs drawing; the loop says how long until the
// next frame is due, and runs each frame's updates and render. Waiting for the display, for events
// and for time, and presenting, are the platform's.
//
// Times are readings of the monotonic clock (richc/time.h) in nanoseconds, passed in, so the tests
// can choose them.

#ifndef RC_APP_PRIVATE_LOOP_H_
#define RC_APP_PRIVATE_LOOP_H_

#include "richc/app/app.h"

typedef struct rc_app_loop {
    rc_app_desc desc;

    // When the last frame ran, and whether one has
    uint64_t last_frame;
    bool started;

    // What the last update returned: how long the app can sleep after last_frame if no event comes
    uint64_t sleep;

    // At fixed steps, the time since the last step, not yet stepped
    uint64_t unstepped;

    // Whether something needs drawing before the app sleeps again: an event came, or the window was
    // shown or resized
    bool redraw;

    // Whether rc_app_quit was called, and with what
    bool quit;
    int32_t status;
} rc_app_loop;

// A loop for the app desc describes, with no frame run yet.
rc_app_loop rc_app_loop_make(const rc_app_desc *desc);

// Run the app's init callback.
void rc_app_loop_init(rc_app_loop *loop);

// Run the app's deinit callback.
void rc_app_loop_deinit(rc_app_loop *loop);

// Pass event to the app, and draw again at the next refresh. Ignored once the app has quit.
void rc_app_loop_event(rc_app_loop *loop, const rc_app_event *event);

// The window needs drawing again: it was shown, uncovered or resized.
void rc_app_loop_redraw(rc_app_loop *loop);

// Stop the app, which then has no more events, updates or renders, with status for rc_app_run.
void rc_app_loop_quit(rc_app_loop *loop, int32_t status);

// How long after now the next frame is due: 0 for the next refresh, or RC_APP_UNTIL_EVENT if
// nothing is due until an event comes (or ever, once the app has quit).
uint64_t rc_app_loop_wait(const rc_app_loop *loop, uint64_t now);

// Run a frame at now: the updates due, then render, unless the app quits first.
void rc_app_loop_frame(rc_app_loop *loop, uint64_t now);

#endif // RC_APP_PRIVATE_LOOP_H_
