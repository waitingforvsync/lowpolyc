// x11.h
//
// Private to richc_app's X11 platform: the window rc_app_run opens, for the code that draws to it.

#ifndef RC_APP_X11_H_
#define RC_APP_X11_H_

#include <X11/Xlib.h>
#include <X11/extensions/sync.h>

#include "richc/math/vec2i.h"

enum {
    // X keycodes run from 8 to 255
    RC_X11_KEYCODES = 256
};

// The last event of each key that the input method kept, by keycode: whether there has been one, and
// its server time, in milliseconds.
typedef struct rc_x11_kept_events {
    bool any[RC_X11_KEYCODES];
    uint32_t time[RC_X11_KEYCODES];
} rc_x11_kept_events;

typedef struct rc_x11_window {
    Display *display;
    Window window;
    Atom wm_protocols;
    Atom wm_state;
    Atom wm_delete_window;
    bool close_requested;

    // The window's size in pixels: as made, then as each ConfigureNotify gives it
    rc_vec2i size;

    // The window manager's _NET_WM_SYNC_REQUEST protocol, by which it freezes the window's
    // updates while it resizes it, until a frame drawn at the new size is ready, rather than show
    // the window with nothing in it: the protocol's atom, the counter we set after that frame
    // (None if the server has no sync extension, so we don't take part), and the value to set it
    // to. A request comes before the ConfigureNotify it is for: sync_requested from one to the
    // other, and sync_due from that until the next frame, drawn or not.
    Atom net_wm_sync_request;
    XSyncCounter sync_counter;
    XSyncValue sync_value;
    bool sync_requested;
    bool sync_due;

    // Whether the window is mapped, whether the window manager has it minimised (its WM_STATE is
    // iconic: under XWayland a minimised window stays mapped), and so whether it is in view, as the
    // app was last told. Nothing is drawn out of view: presenting an unmapped window may not wait
    // for the display.
    bool mapped;
    bool iconic;
    bool in_view;

    // After a frame that presented nothing, so didn't wait for the display, when the next may run:
    // a refresh later, on the monotonic clock in nanoseconds
    uint64_t next_frame_at;

    // Whether the window has the keyboard, and the mouse is over it, as the app was last told: X
    // reports some changes twice over (as a grab begins and as it ends),
    // and the app hears each once
    bool focused;
    bool pointer_inside;

    // The X modifier masks alt, super and num lock are on, which the server's modifier mapping
    // decides; shift, ctrl and caps lock have fixed ones
    uint32_t alt_mask;
    uint32_t super_mask;
    uint32_t num_lock_mask;

    // The rc_modifier bits as of the last key event, for the key ups sent on losing focus
    uint8_t modifiers;

    // The input method that turns key presses into text, and our context in it; both NULL if the
    // display has none
    XIM im;
    XIC ic;

    // Which keys are down, by keycode, so a held key's repeats are not taken for new presses
    bool key_down[RC_X11_KEYCODES];

    // The presses and releases the input method kept, as it may hand them back later
    rc_x11_kept_events kept_presses;
    rc_x11_kept_events kept_releases;
} rc_x11_window;

// The window rc_app_run has open, or NULL outside it.
const rc_x11_window *rc_x11_app_window(void);

#endif // RC_APP_X11_H_
