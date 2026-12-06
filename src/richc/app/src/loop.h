// loop.h
//
// Private to richc_app: the frame loop, which every platform shares. The platform passes on the
// input it sees, as events, and says when the window needs drawing; the loop passes each event to
// its callback, says whether a frame is due, and runs each frame's resize, updates and render.
// Waiting for the display and for input, and presenting, are the platform's.
//
// Times are readings of the monotonic clock (richc/time.h) in nanoseconds, passed in, so the tests
// can choose them.

#ifndef RC_APP_PRIVATE_LOOP_H_
#define RC_APP_PRIVATE_LOOP_H_

#include "richc/app/app.h"

// The kinds of input, each with its callback in rc_app_desc. app.js sends the module these values.
typedef enum rc_app_event_type {
    RC_APP_EVENT_TYPE_NONE = 0,
    RC_APP_EVENT_TYPE_KEY_DOWN,
    RC_APP_EVENT_TYPE_KEY_UP,
    RC_APP_EVENT_TYPE_KEY_REPEAT,
    RC_APP_EVENT_TYPE_CHAR,
    RC_APP_EVENT_TYPE_MOUSE_DOWN,
    RC_APP_EVENT_TYPE_MOUSE_UP,
    RC_APP_EVENT_TYPE_MOUSE_MOVE,
    RC_APP_EVENT_TYPE_MOUSE_WHEEL,
    RC_APP_EVENT_TYPE_MOUSE_ENTER,
    RC_APP_EVENT_TYPE_MOUSE_LEAVE,
    RC_APP_EVENT_TYPE_FOCUS_GAINED,
    RC_APP_EVENT_TYPE_FOCUS_LOST,
    RC_APP_EVENT_TYPE_SHOWN,
    RC_APP_EVENT_TYPE_HIDDEN
} rc_app_event_type;

// One piece of input, as the platform passes it on: what its callback takes, and nothing else.
typedef struct rc_app_event {
    rc_vec2i position;   // mouse buttons and moves
    rc_vec2f wheel;      // the mouse wheel
    uint32_t key;        // rc_key, for keys
    uint32_t codepoint;  // for chars: the character, or the editing key's rc_key
    uint16_t scancode;   // rc_scancode, for keys
    uint8_t type;        // rc_app_event_type
    uint8_t modifiers;   // rc_modifier bits, for keys, chars and the mouse
    uint8_t button;      // rc_mouse_button, for mouse buttons
} rc_app_event;

typedef struct rc_app_loop {
    rc_app_desc desc;

    // When the last frame ran, and whether one has
    uint64_t last_frame;
    bool started;

    // What the last update returned: whether the app sleeps until an event
    uint8_t next;  // rc_app_next

    // At fixed steps, the time since the last step, not yet stepped
    uint64_t unstepped;

    // Whether something needs drawing before the app sleeps again: an event came, or the window was
    // shown or resized
    bool redraw;

    // The size resize was last given, which a frame at another size gives it again
    rc_vec2i size;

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

// Pass event to its callback, and if there was one, draw again at the next refresh, unless the
// event is the window being hidden. Being shown always draws again. Ignored once the app has quit.
void rc_app_loop_event(rc_app_loop *loop, const rc_app_event *event);

// The window needs drawing again: it was shown, uncovered or resized.
void rc_app_loop_redraw(rc_app_loop *loop);

// Stop the app, which then has no more events, updates or renders, with status for rc_app_run.
void rc_app_loop_quit(rc_app_loop *loop, int32_t status);

// Whether a frame is due at the next refresh. If not, none is until an event comes (or ever, once
// the app has quit).
bool rc_app_loop_is_frame_due(const rc_app_loop *loop);

// Run a frame at now, with the window size pixels: resize if the size is new (or the frame is the
// first), the updates due, then render, unless the app quits first. The first frame, and the first
// after a sleep, runs one update, as rc_app_desc says.
void rc_app_loop_frame(rc_app_loop *loop, uint64_t now, rc_vec2i size);

#endif // RC_APP_PRIVATE_LOOP_H_
