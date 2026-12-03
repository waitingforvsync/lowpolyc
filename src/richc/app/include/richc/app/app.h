// app.h
//
// The application: one window (a canvas, on wasm), its input, and the frame loop.
//
// The host owns the loop. rc_app_run takes an rc_app_desc holding the window settings and the
// callbacks. Natively it runs the loop and returns once the window closes; on wasm it returns at
// once, and the page calls back in for each render, update and event. Either way the app's state
// has to outlive the call to rc_app_run, so it lives in static storage or an arena, never on the
// stack.
//
// The loop is the browser's, everywhere. render runs at display refreshes, and what it draws is
// presented when it returns, so there is no present call. update runs either once before each
// render (lockstep) or at fixed steps, as rc_app_desc says, and always once before the first
// render. Each update says how long the app can sleep if nothing happens: 0 renders again at the
// next refresh, as a game does, and RC_APP_UNTIL_EVENT sleeps until an event, as an idle editor
// does. An event, or the window being shown or resized, always brings a render at the next
// refresh.
//
// render draws the state that event and update left, and changes nothing they read: it may run
// any number of times between updates, or not at all while the window is hidden, and nothing
// would show a change it made. What it keeps for itself (buffers it fills, a depth texture for the
// window's size) is a cache of what it draws.
//
// The functions below may be called from any callback. A later option will run render (with init
// and deinit) on a thread of its own, with event and update on the main thread, so state that
// update writes and render reads will then need handing over.

#ifndef RC_APP_APP_H_
#define RC_APP_APP_H_

#include "richc/app/keys.h"
#include "richc/math/vec2i.h"
#include "richc/str.h"

// ---- input ----

typedef enum rc_app_event_type {
    RC_APP_EVENT_TYPE_NONE,

    // A key went down or came up: once each per press, however long the key is held. For keys as
    // controls (by scancode) and hotkeys (by keycode and modifiers).
    RC_APP_EVENT_TYPE_KEY_DOWN,
    RC_APP_EVENT_TYPE_KEY_UP,

    // A held key, at the system's auto-repeat rate, between its down and its up. For the few
    // hotkeys that should repeat, such as undo; everything else can ignore it.
    RC_APP_EVENT_TYPE_KEY_REPEAT,

    // Typing, for text fields: a character, after the layout, shift, caps lock, AltGr, dead keys
    // and compose have had their say; or an editing key (an arrow, home, end, page up or down,
    // insert, delete, backspace, tab, enter or escape), as its rc_key. Repeats while the key is
    // held. Ctrl or super with a character key is a hotkey rather than typing, so gives no char.
    RC_APP_EVENT_TYPE_CHAR
} rc_app_event_type;

// Something that happened to the window, passed to the event callback.
typedef struct rc_app_event {
    uint8_t type;        // rc_app_event_type
    uint8_t modifiers;   // rc_modifier bits, for key and char events, including the event's own key
    uint16_t scancode;   // rc_scancode, for key events
    uint32_t key;        // rc_key, for key events
    uint32_t codepoint;  // for char events: the character, or the editing key's rc_key
} rc_app_event;

// ---- running ----

// The window and the callbacks. Zero fields mean the default, and any callback may be NULL.
typedef struct rc_app_desc {
    rc_str title;
    // The window's size in pixels, each side 0 for the default of 1280 by 720, and the least the
    // user can resize it to, 0 for no limit, which the size is raised to if it is smaller. Both are
    // ignored on wasm, where the page sizes the canvas.
    rc_vec2i size;
    rc_vec2i min_size;
    void *user;       // passed to every callback

    // In nanoseconds: 0 runs update once before each render; otherwise update runs at fixed
    // steps of update_interval, catching up before each render. Either way, updates never cover
    // more than RC_APP_MAX_CATCH_UP at once beyond the sleep the last update asked for: after a
    // stall (a hidden page, a laptop asleep, a debugger), the rest of the time is dropped. A long
    // sleep at short steps catches up all at once on waking (a second at 1 ms is a thousand
    // updates), so an app that sleeps long wants long steps, or lockstep.
    uint64_t update_interval;

    // Once, before anything else. gfx may be used here, in render and in deinit, and nowhere else.
    void (*init)(void *user);

    // For each event, between renders. A render follows at the next refresh.
    void (*event)(void *user, const rc_app_event *event);

    // Advance the app's state by elapsed nanoseconds: update_interval at fixed steps; in lockstep
    // the time since the last update, capped as above, and 0 the first time. Returns how long, in
    // nanoseconds, until the app needs to run again if no event comes: 0 for the next refresh, or
    // RC_APP_UNTIL_EVENT. With no update, the app renders at every refresh.
    uint64_t (*update)(void *user, uint64_t elapsed);

    // Draw, at a display refresh, after an update, an event, or the window being shown or resized.
    // What it draws is presented when it returns. At fixed steps, fraction is the time since the
    // last update as a fraction of update_interval, from 0 to 1 (just short of a step, it can round
    // to 1), for drawing the state between the last two updates, lerp(previous, current,
    // fraction): a step behind, but moving smoothly. In lockstep it is always 1, the current state.
    void (*render)(void *user, float fraction);

    // Once, after the last render, if init ran (natively; a page is simply closed). It runs even
    // if init called rc_app_quit.
    void (*deinit)(void *user);
} rc_app_desc;

// The most time updates cover at once beyond a sleep they asked for, in nanoseconds: a quarter of
// a second.
#define RC_APP_MAX_CATCH_UP 250000000ull

// What update returns to sleep until an event comes.
#define RC_APP_UNTIL_EVENT UINT64_MAX

// Open the window and run the app. Natively, returns once the window closes: 0, or the status
// given to rc_app_quit, or non-zero if the window could not be opened. On wasm, returns 0 at once.
// desc is copied, so it need not outlive the call.
int32_t rc_app_run(const rc_app_desc *desc);

// The window's size in pixels: the canvas's, on wasm.
rc_vec2i rc_app_size(void);

// Stop: no more events, updates or renders. Natively the window closes, deinit runs and rc_app_run
// returns status; on wasm the page stays as it is. Called from init, there is no first render.
void rc_app_quit(int32_t status);

// ---- the entry point ----

// Define the program's entry point, to call fn, an int32_t (*)(void) that typically returns
// rc_app_run's result, and give back what fn returns. Written once at file scope, with no
// semicolon after it: RC_MAIN(run). Natively it defines main, and on wasm the start export that
// the page's script (richc's run.js) calls once the module has loaded. On Windows it will define
// WinMain, once that platform exists.
#if defined(__wasm__)
#  define RC_MAIN(fn) \
    __attribute__((export_name("start"))) int32_t rc_app_start_(void); \
    int32_t rc_app_start_(void) \
    { \
        return fn(); \
    }
#else
#  define RC_MAIN(fn) \
    int main(void) \
    { \
        return (int)fn(); \
    }
#endif

#endif // RC_APP_APP_H_
