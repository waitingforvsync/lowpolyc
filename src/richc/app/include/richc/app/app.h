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
// render. Each update says what comes next if nothing happens: another frame at the next refresh,
// as a game wants, or sleep until an event, as an idle editor wants. Input the app has a callback
// for, or the window being shown or resized, always brings a render at the next refresh, and a
// resize brings one at once, so the window is drawn at its new size as it changes. Input it has no
// callback for brings nothing, so an idle app stays idle as the mouse passes over it. Waking from a
// sleep, the loop starts over as at the first frame, so the time asleep is never updated.
//
// Each kind of input has a callback of its own, called as it comes, between frames. A frame then
// runs resize, if the window's size has changed since the last frame (and before the first), then
// the updates, then render. However often the size changes between frames, resize runs once, just
// before the render it is for. So input can come after the window has changed size and before
// resize hears of it: its positions are in the window as it is now.
//
// render draws the state that the input callbacks, resize and update left, and changes nothing
// they read: it may run any number of times between updates, or not at all while the window is
// hidden, and nothing would show a change it made. What it keeps for itself (buffers it fills) is
// a cache of what it draws. What depends on the window's size (a depth texture, a projection) is
// best made in resize.
//
// The functions below may be called from any callback. A later option will run render (with init,
// resize and deinit) on a thread of its own, with input and update on the main thread, so state
// that update writes and render reads will then need handing over.

#ifndef RC_APP_APP_H_
#define RC_APP_APP_H_

#include "richc/app/keys.h"
#include "richc/math/vec2f.h"
#include "richc/math/vec2i.h"
#include "richc/str.h"

// ---- input ----

// A mouse button.
typedef enum rc_mouse_button {
    RC_MOUSE_BUTTON_NONE = 0,
    RC_MOUSE_BUTTON_LEFT,
    RC_MOUSE_BUTTON_RIGHT,
    RC_MOUSE_BUTTON_MIDDLE,
    RC_MOUSE_BUTTON_BACK,
    RC_MOUSE_BUTTON_FORWARD
} rc_mouse_button;

// ---- running ----

// What update wants next, if no input comes.
typedef enum rc_app_next {
    RC_APP_NEXT_REFRESH = 0,  // another frame at the next refresh
    RC_APP_NEXT_EVENT         // sleep until an event
} rc_app_next;

// The window and the callbacks. Zero fields mean the default, and any callback may be NULL. Input
// with a callback, and the window being shown, brings a render at the next refresh. Positions are
// in the window's pixels (the canvas's, on wasm), from its top left;
// modifiers are rc_modifier bits.
typedef struct rc_app_desc {
    rc_str title;

    // The window's size in pixels, each side 0 for the default of 1280 by 720, and the least the
    // user can resize it to, 0 for no limit, which the size is raised to if it is smaller. Both are
    // ignored on wasm, where the page sizes the canvas.
    rc_vec2i size;
    rc_vec2i min_size;

    void *user;  // passed to every callback

    // In nanoseconds: 0 runs update once before each render (lockstep); otherwise update runs at
    // fixed steps of update_interval, catching up before each render. Either way, updates never
    // cover more than RC_APP_MAX_CATCH_UP at once: after a stall (a hidden page, a laptop asleep,
    // a debugger), the rest of the time is dropped.
    uint64_t update_interval;

    // ---- the frame ----

    // Once, before anything else. gfx may be used here, in resize, in render and in deinit, and
    // nowhere else.
    void (*init)(void *user);

    // The window is size pixels: at the start of the first frame, and of each frame after its size
    // changes, before the updates.
    void (*resize)(void *user, rc_vec2i size);

    // Advance the app's state by elapsed nanoseconds: update_interval at fixed steps; in lockstep
    // the time since the last update, capped as above. Returns what comes next if no input does. At
    // the first frame, and the first after a sleep, update runs just once, covering 0 in lockstep
    // and one step at fixed steps: a step of the app's time, not time that passed, so an app that
    // sleeps while input keeps coming steps once a refresh. At fixed steps, the last step's answer
    // stands. With no update, the app renders at every refresh.
    rc_app_next (*update)(void *user, uint64_t elapsed);

    // Draw the window, size pixels, at a display refresh: after an update that asked for one, input
    // the app has a callback for, or the window being shown or resized. What it draws is presented
    // when it returns. At fixed steps, fraction is the time since the last update as a fraction of
    // update_interval, from 0 to 1 (just short of a step, it can round to 1), for drawing the state
    // between the last two updates, lerp(previous, current, fraction): a step behind, but moving
    // smoothly. In lockstep it is always 1, the current state.
    void (*render)(void *user, rc_vec2i size, float fraction);

    // Once, after the last render, if init ran (natively; a page is simply closed). It runs even
    // if init called rc_app_quit.
    void (*deinit)(void *user);

    // ---- the keyboard ----

    // A key went down or came up: once each per press, however long the key is held. For keys as
    // controls (by scancode) and hotkeys (by key and modifiers), which include the key's own.
    void (*key_down)(void *user, rc_scancode scancode, rc_key key, uint8_t modifiers);
    void (*key_up)(void *user, rc_scancode scancode, rc_key key, uint8_t modifiers);

    // A held key, at the system's auto-repeat rate, between its down and its up. For the few
    // hotkeys that should repeat, such as undo; everything else can leave it NULL.
    void (*key_repeat)(void *user, rc_scancode scancode, rc_key key, uint8_t modifiers);

    // Typing, for text fields: a character, after the layout, shift, caps lock, AltGr, dead keys
    // and compose have had their say; or an editing key (an arrow, home, end, page up or down,
    // insert, delete, backspace, tab, enter or escape), as its rc_key. Repeats while the key is
    // held. Ctrl or super with a character key is a hotkey rather than typing, so gives none.
    void (*char_typed)(void *user, uint32_t codepoint, uint8_t modifiers);

    // ---- the mouse ----

    // A button went down or came up. While one is down, the window has the mouse: moves and the
    // button's up come to it even outside it.
    void (*mouse_down)(void *user, rc_mouse_button button, rc_vec2i position, uint8_t modifiers);
    void (*mouse_up)(void *user, rc_mouse_button button, rc_vec2i position, uint8_t modifiers);

    // The mouse moved, over the window or while it has the mouse.
    void (*mouse_move)(void *user, rc_vec2i position, uint8_t modifiers);

    // The wheel turned, or a trackpad scrolled: about 1 for each click of a wheel, positive y
    // towards the user (scrolling down the page) and positive x to the right.
    void (*mouse_wheel)(void *user, rc_vec2f delta, uint8_t modifiers);

    // The mouse came over the window, or left it.
    void (*mouse_enter)(void *user);
    void (*mouse_leave)(void *user);

    // ---- the window ----

    // The window gained or lost the keyboard. On losing it, every key held gets its up first.
    void (*focus_gained)(void *user);
    void (*focus_lost)(void *user);

    // The window came into view, or went out of it: minimised, or a page in a hidden tab. Nothing
    // renders while it is hidden.
    void (*shown)(void *user);
    void (*hidden)(void *user);
} rc_app_desc;

// The most time updates cover at once, in nanoseconds: a quarter of a second.
#define RC_APP_MAX_CATCH_UP 250000000ull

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
