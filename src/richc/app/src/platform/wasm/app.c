// app.c
//
// wasm32: the app on a web page. The page's script (app.js) owns the canvas and the browser's
// loop: rc_app_run sets the app up and returns, then the script calls rc_wasm_frame on the
// animation frames we ask for, rc_wasm_key, rc_wasm_char, rc_wasm_mouse, rc_wasm_wheel and
// rc_wasm_window for input, and rc_wasm_resize when the canvas changes size.

#include "richc/app/app.h"

#include "gfx/present.h"
#include "keys.h"
#include "loop.h"
#include "richc/time.h"

// Set the page's title from UTF-8 text.
__attribute__((import_module("richc"), import_name("app_set_title")))
void rc_wasm_set_title_(const char *data, uint32_t len);

// Call rc_wasm_frame at the next animation frame if due, or cancel any frame asked for before.
__attribute__((import_module("richc"), import_name("app_schedule_frame")))
void rc_wasm_schedule_frame_(bool due);

// The canvas's size in device pixels.
__attribute__((import_module("richc"), import_name("app_canvas_width")))
uint32_t rc_wasm_canvas_width_(void);

__attribute__((import_module("richc"), import_name("app_canvas_height")))
uint32_t rc_wasm_canvas_height_(void);

// The app's loop, which outlives rc_app_run.
static rc_app_loop rc_wasm_loop;

// Whether rc_app_run has run, so the page's calls have an app to go to.
static bool rc_wasm_running;


// Ask the page for the next frame the loop wants, or for none.
static void rc_wasm_schedule(void)
{
    rc_wasm_schedule_frame_(rc_app_loop_is_frame_due(&rc_wasm_loop));
}


int32_t rc_app_run(const rc_app_desc *desc)
{
    rc_wasm_loop = rc_app_loop_make(desc);
    rc_wasm_running = true;
    if (!rc_str_is_empty(desc->title)) {
        rc_wasm_set_title_(desc->title.data, desc->title.len);
    }

    rc_app_loop_init(&rc_wasm_loop);
    rc_wasm_schedule();
    return 0;
}


rc_vec2i rc_app_size(void)
{
    return rc_vec2i_make((int32_t)rc_wasm_canvas_width_(), (int32_t)rc_wasm_canvas_height_());
}


void rc_app_quit(int32_t status)
{
    RC_ASSERT(rc_wasm_running);
    rc_app_loop_quit(&rc_wasm_loop, status);
    rc_wasm_schedule();
}


// ---- called by the page ----

// An animation frame we asked for. If nothing is due by then (the app quit), it draws nothing.
__attribute__((export_name("rc_wasm_frame")))
void rc_wasm_frame(void);

void rc_wasm_frame(void)
{
    if (!rc_wasm_running) {
        return;
    }

    // The browser presents the canvas when the animation frame callback returns
    if (rc_app_loop_is_frame_due(&rc_wasm_loop)) {
        rc_app_loop_frame(&rc_wasm_loop, rc_time_now_ns(), rc_app_size());

        // Animation frames pace the loop, so whether anything was shown doesn't matter here
        (void)rc_gfx_present();
    }

    rc_wasm_schedule();
}


// The canvas changed size, which cleared it, so draw it again now. app.js calls this from an
// animation frame that finds the size changed, in place of rc_wasm_frame, and from a
// ResizeObserver, whose callbacks run after the animation frame callbacks but before the page is
// painted, so a canvas resized while the app sleeps shows its new size at once rather than blank
// for a frame. An animation frame that drew at the new size leaves the ResizeObserver nothing to
// do, so a refresh draws once.
__attribute__((export_name("rc_wasm_resize")))
void rc_wasm_resize(void);

void rc_wasm_resize(void)
{
    if (rc_wasm_running) {
        rc_app_loop_redraw(&rc_wasm_loop);
        rc_wasm_frame();
    }
}


// Pass event to the app, and draw again.
static void rc_wasm_send(rc_app_event event)
{
    if (rc_wasm_running) {
        rc_app_loop_event(&rc_wasm_loop, &event);
        rc_wasm_schedule();
    }
}


// A key event: type is an rc_app_event_type and scancode an rc_scancode, both mapped by app.js
// from KeyboardEvent.code, layout_char the character the key types in the current layout with no
// modifiers (0 if the browser cannot say), and modifiers rc_modifier bits.
__attribute__((export_name("rc_wasm_key")))
void rc_wasm_key(uint32_t type, uint32_t scancode, uint32_t layout_char, uint32_t modifiers);

void rc_wasm_key(uint32_t type, uint32_t scancode, uint32_t layout_char, uint32_t modifiers)
{
    rc_wasm_send((rc_app_event) {
        .type = (uint8_t)type,
        .modifiers = (uint8_t)modifiers,
        .scancode = (uint16_t)scancode,
        .key = rc_app_keycode((rc_scancode)scancode, layout_char)
    });
}


// A char event: a character, or an editing key's rc_key, which app.js takes from KeyboardEvent.key.
__attribute__((export_name("rc_wasm_char")))
void rc_wasm_char(uint32_t codepoint, uint32_t modifiers);

void rc_wasm_char(uint32_t codepoint, uint32_t modifiers)
{
    rc_wasm_send((rc_app_event) {.type = RC_APP_EVENT_TYPE_CHAR, .modifiers = (uint8_t)modifiers, .codepoint = codepoint});
}


// A mouse event: type is an rc_app_event_type (a button down or up, a move, or the mouse coming
// over the canvas or leaving it), button an rc_mouse_button, at x and y in the canvas's pixels,
// with modifiers rc_modifier bits.
__attribute__((export_name("rc_wasm_mouse")))
void rc_wasm_mouse(uint32_t type, uint32_t button, int32_t x, int32_t y, uint32_t modifiers);

void rc_wasm_mouse(uint32_t type, uint32_t button, int32_t x, int32_t y, uint32_t modifiers)
{
    rc_wasm_send((rc_app_event) {
        .type = (uint8_t)type,
        .button = (uint8_t)button,
        .position = rc_vec2i_make(x, y),
        .modifiers = (uint8_t)modifiers
    });
}


// The wheel turned by dx and dy, in clicks, which app.js works out from the browser's delta.
__attribute__((export_name("rc_wasm_wheel")))
void rc_wasm_wheel(float dx, float dy, uint32_t modifiers);

void rc_wasm_wheel(float dx, float dy, uint32_t modifiers)
{
    rc_wasm_send((rc_app_event) {.type = RC_APP_EVENT_TYPE_MOUSE_WHEEL, .wheel = rc_vec2f_make(dx, dy), .modifiers = (uint8_t)modifiers});
}


// An event that carries nothing but its type, an rc_app_event_type: the page gaining or losing the
// keyboard, or being shown or hidden.
__attribute__((export_name("rc_wasm_window")))
void rc_wasm_window(uint32_t type);

void rc_wasm_window(uint32_t type)
{
    rc_wasm_send((rc_app_event) {.type = (uint8_t)type});
}
