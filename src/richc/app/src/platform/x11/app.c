// app.c
//
// X11, through Xlib: one window, its events, and the native frame loop.

#include "richc/app/app.h"

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <locale.h>
#include <poll.h>

#include "gfx/present.h"
#include "keys.h"
#include "loop.h"
#include "platform/x11/x11.h"
#include "richc/gfx/gfx.h"
#include "richc/print.h"
#include "richc/time.h"

enum {
    RC_X11_DEFAULT_WIDTH = 1280,
    RC_X11_DEFAULT_HEIGHT = 720,

    // The events we ask the window for. The input method may want more of its own.
    RC_X11_EVENT_MASK = KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | EnterWindowMask |
                        LeaveWindowMask | FocusChangeMask | StructureNotifyMask | ExposureMask | PropertyChangeMask
};

// The open window and its loop, while rc_app_run is running.
static const rc_x11_window *rc_x11_open_window;
static rc_app_loop *rc_x11_loop;


// Every current X server (Xorg with evdev or libinput, and XWayland) numbers keys by their Linux
// evdev code plus 8, which names a physical position whatever the layout.
enum {
    RC_X11_EVDEV_OFFSET = 8,

    // The evdev codes we map: the keys of a full PC keyboard
    RC_X11_EVDEV_CODES = 128
};

// Scancodes by evdev code.
static const uint8_t rc_x11_scancodes[RC_X11_EVDEV_CODES] = {
    [1] = RC_SCANCODE_ESCAPE,
    [2] = RC_SCANCODE_1,
    [3] = RC_SCANCODE_2,
    [4] = RC_SCANCODE_3,
    [5] = RC_SCANCODE_4,
    [6] = RC_SCANCODE_5,
    [7] = RC_SCANCODE_6,
    [8] = RC_SCANCODE_7,
    [9] = RC_SCANCODE_8,
    [10] = RC_SCANCODE_9,
    [11] = RC_SCANCODE_0,
    [12] = RC_SCANCODE_MINUS,
    [13] = RC_SCANCODE_EQUALS,
    [14] = RC_SCANCODE_BACKSPACE,
    [15] = RC_SCANCODE_TAB,
    [16] = RC_SCANCODE_Q,
    [17] = RC_SCANCODE_W,
    [18] = RC_SCANCODE_E,
    [19] = RC_SCANCODE_R,
    [20] = RC_SCANCODE_T,
    [21] = RC_SCANCODE_Y,
    [22] = RC_SCANCODE_U,
    [23] = RC_SCANCODE_I,
    [24] = RC_SCANCODE_O,
    [25] = RC_SCANCODE_P,
    [26] = RC_SCANCODE_LEFT_BRACKET,
    [27] = RC_SCANCODE_RIGHT_BRACKET,
    [28] = RC_SCANCODE_ENTER,
    [29] = RC_SCANCODE_LEFT_CTRL,
    [30] = RC_SCANCODE_A,
    [31] = RC_SCANCODE_S,
    [32] = RC_SCANCODE_D,
    [33] = RC_SCANCODE_F,
    [34] = RC_SCANCODE_G,
    [35] = RC_SCANCODE_H,
    [36] = RC_SCANCODE_J,
    [37] = RC_SCANCODE_K,
    [38] = RC_SCANCODE_L,
    [39] = RC_SCANCODE_SEMICOLON,
    [40] = RC_SCANCODE_APOSTROPHE,
    [41] = RC_SCANCODE_GRAVE,
    [42] = RC_SCANCODE_LEFT_SHIFT,
    [43] = RC_SCANCODE_BACKSLASH,
    [44] = RC_SCANCODE_Z,
    [45] = RC_SCANCODE_X,
    [46] = RC_SCANCODE_C,
    [47] = RC_SCANCODE_V,
    [48] = RC_SCANCODE_B,
    [49] = RC_SCANCODE_N,
    [50] = RC_SCANCODE_M,
    [51] = RC_SCANCODE_COMMA,
    [52] = RC_SCANCODE_PERIOD,
    [53] = RC_SCANCODE_SLASH,
    [54] = RC_SCANCODE_RIGHT_SHIFT,
    [55] = RC_SCANCODE_KP_MULTIPLY,
    [56] = RC_SCANCODE_LEFT_ALT,
    [57] = RC_SCANCODE_SPACE,
    [58] = RC_SCANCODE_CAPS_LOCK,
    [59] = RC_SCANCODE_F1,
    [60] = RC_SCANCODE_F2,
    [61] = RC_SCANCODE_F3,
    [62] = RC_SCANCODE_F4,
    [63] = RC_SCANCODE_F5,
    [64] = RC_SCANCODE_F6,
    [65] = RC_SCANCODE_F7,
    [66] = RC_SCANCODE_F8,
    [67] = RC_SCANCODE_F9,
    [68] = RC_SCANCODE_F10,
    [69] = RC_SCANCODE_NUM_LOCK,
    [70] = RC_SCANCODE_SCROLL_LOCK,
    [71] = RC_SCANCODE_KP_7,
    [72] = RC_SCANCODE_KP_8,
    [73] = RC_SCANCODE_KP_9,
    [74] = RC_SCANCODE_KP_MINUS,
    [75] = RC_SCANCODE_KP_4,
    [76] = RC_SCANCODE_KP_5,
    [77] = RC_SCANCODE_KP_6,
    [78] = RC_SCANCODE_KP_PLUS,
    [79] = RC_SCANCODE_KP_1,
    [80] = RC_SCANCODE_KP_2,
    [81] = RC_SCANCODE_KP_3,
    [82] = RC_SCANCODE_KP_0,
    [83] = RC_SCANCODE_KP_PERIOD,
    [86] = RC_SCANCODE_NON_US_BACKSLASH,
    [87] = RC_SCANCODE_F11,
    [88] = RC_SCANCODE_F12,
    [96] = RC_SCANCODE_KP_ENTER,
    [97] = RC_SCANCODE_RIGHT_CTRL,
    [98] = RC_SCANCODE_KP_DIVIDE,
    [99] = RC_SCANCODE_PRINT_SCREEN,
    [100] = RC_SCANCODE_RIGHT_ALT,
    [102] = RC_SCANCODE_HOME,
    [103] = RC_SCANCODE_UP,
    [104] = RC_SCANCODE_PAGE_UP,
    [105] = RC_SCANCODE_LEFT,
    [106] = RC_SCANCODE_RIGHT,
    [107] = RC_SCANCODE_END,
    [108] = RC_SCANCODE_DOWN,
    [109] = RC_SCANCODE_PAGE_DOWN,
    [110] = RC_SCANCODE_INSERT,
    [111] = RC_SCANCODE_DELETE,
    [117] = RC_SCANCODE_KP_EQUALS,
    [119] = RC_SCANCODE_PAUSE,
    [125] = RC_SCANCODE_LEFT_SUPER,
    [126] = RC_SCANCODE_RIGHT_SUPER,
    [127] = RC_SCANCODE_MENU
};

// The scancode of an X keycode.
static rc_scancode rc_x11_scancode(uint32_t keycode)
{
    if (keycode < RC_X11_EVDEV_OFFSET) {
        return RC_SCANCODE_NONE;
    }

    if (keycode - RC_X11_EVDEV_OFFSET >= RC_X11_EVDEV_CODES) {
        return RC_SCANCODE_NONE;
    }

    return (rc_scancode)rc_x11_scancodes[keycode - RC_X11_EVDEV_OFFSET];
}


// A character of typed text, and how many bytes it took.
typedef struct rc_x11_char {
    uint32_t codepoint;
    uint32_t size;
} rc_x11_char;


// How many continuation bytes follow a UTF-8 lead byte.
static uint32_t rc_x11_utf8_continuations(uint32_t lead)
{
    if (lead >= 0xF0) {
        return 3;
    }

    if (lead >= 0xE0) {
        return 2;
    }

    return lead >= 0xC0 ? 1 : 0;
}


// The bits of a code point a UTF-8 lead byte holds: those below its run of high ones and the zero
// after them.
static uint32_t rc_x11_utf8_lead_bits(uint32_t lead, uint32_t extra)
{
    return lead & (0x7Fu >> (extra + 1));
}


// The character at the start of text, which holds len (non-zero) bytes of UTF-8. Malformed UTF-8
// gives U+FFFD for its first byte.
static rc_x11_char rc_x11_decode_utf8(const unsigned char *text, uint32_t len)
{
    uint32_t lead = text[0];
    uint32_t extra = rc_x11_utf8_continuations(lead);
    uint32_t codepoint = rc_x11_utf8_lead_bits(lead, extra);
    rc_x11_char malformed = {.codepoint = 0xFFFD, .size = 1};

    if (extra == 0) {
        return lead < 0x80 ? (rc_x11_char) {.codepoint = lead, .size = 1} : malformed;
    }

    if (lead >= 0xF8) {
        return malformed;
    }

    if (extra >= len) {
        return malformed;
    }

    for (uint32_t i = 1; i <= extra; i++) {
        if ((text[i] & 0xC0) != 0x80) {
            return malformed;
        }

        codepoint = (codepoint << 6) | (text[i] & 0x3F);
    }

    return (rc_x11_char) {.codepoint = codepoint, .size = extra + 1};
}


// True for a keysym of a printable Latin-1 character, whose value is its code point.
static bool rc_x11_keysym_is_latin1(KeySym keysym)
{
    bool ascii = keysym >= 0x20 && keysym <= 0x7E;
    bool upper_half = keysym >= 0xA0 && keysym <= 0xFF;

    return ascii || upper_half;
}


// The character a keysym types, or 0 if it is not a character, or is one of the legacy non-Latin
// keysyms without a Unicode form (which keycodes replace with the US character anyway).
static uint32_t rc_x11_keysym_char(KeySym keysym)
{
    if (rc_x11_keysym_is_latin1(keysym)) {
        return (uint32_t)keysym;
    }

    // Keysyms from 0x01000000 up hold a code point in their low 24 bits
    if ((keysym & 0xFF000000) == 0x01000000) {
        return (uint32_t)(keysym & 0x00FFFFFF);
    }

    return 0;
}


// The keycode of a key event: its scancode, and the character its key types in the layout the
// event was typed in, with no modifiers.
static uint32_t rc_x11_keycode(const rc_x11_window *w, const XKeyEvent *xkey)
{
    uint32_t group = XkbGroupForCoreState(xkey->state);
    KeySym keysym = XkbKeycodeToKeysym(w->display, (KeyCode)xkey->keycode, (int)group, 0);

    return rc_app_keycode(rc_x11_scancode(xkey->keycode), rc_x11_keysym_char(keysym));
}


// The editing key a keysym stands for in char events, or 0. The keypad's count too, when num lock
// makes them move rather than type digits.
static uint32_t rc_x11_editing_key(KeySym keysym)
{
    switch (keysym) {
        case XK_BackSpace:
            return RC_KEY_BACKSPACE;
        case XK_Tab:
        case XK_ISO_Left_Tab:
            return RC_KEY_TAB;
        case XK_Return:
        case XK_KP_Enter:
            return RC_KEY_ENTER;
        case XK_Escape:
            return RC_KEY_ESCAPE;
        case XK_Left:
        case XK_KP_Left:
            return RC_KEY_LEFT;
        case XK_Right:
        case XK_KP_Right:
            return RC_KEY_RIGHT;
        case XK_Up:
        case XK_KP_Up:
            return RC_KEY_UP;
        case XK_Down:
        case XK_KP_Down:
            return RC_KEY_DOWN;
        case XK_Home:
        case XK_KP_Home:
            return RC_KEY_HOME;
        case XK_End:
        case XK_KP_End:
            return RC_KEY_END;
        case XK_Prior:
        case XK_KP_Prior:
            return RC_KEY_PAGE_UP;
        case XK_Next:
        case XK_KP_Next:
            return RC_KEY_PAGE_DOWN;
        case XK_Insert:
        case XK_KP_Insert:
            return RC_KEY_INSERT;
        case XK_Delete:
        case XK_KP_Delete:
            return RC_KEY_DELETE;
        default:
            return 0;
    }
}


// True for the keysym of an alt (or meta) key.
static bool rc_x11_keysym_is_alt(KeySym keysym)
{
    switch (keysym) {
        case XK_Alt_L:
        case XK_Alt_R:
        case XK_Meta_L:
        case XK_Meta_R:
            return true;
        default:
            return false;
    }
}


// If keysym is alt, super or num lock, note that its key sits on the X modifier mask.
static void rc_x11_note_modifier_key(rc_x11_window *w, KeySym keysym, uint32_t mask)
{
    if (rc_x11_keysym_is_alt(keysym)) {
        w->alt_mask |= mask;
    }
    else if (keysym == XK_Super_L || keysym == XK_Super_R) {
        w->super_mask |= mask;
    }
    else if (keysym == XK_Num_Lock) {
        w->num_lock_mask |= mask;
    }
}


// Find which X modifier masks alt, super and num lock are on. The server may move them, and says
// so with a MappingNotify.
static void rc_x11_read_modifier_masks(rc_x11_window *w)
{
    XModifierKeymap *map = XGetModifierMapping(w->display);

    w->alt_mask = 0;
    w->super_mask = 0;
    w->num_lock_mask = 0;

    // Rows 0 to 2 are shift, lock and control; rows 3 to 7 are Mod1 to Mod5
    for (int row = 3; row < 8; row++) {
        for (int i = 0; i < map->max_keypermod; i++) {
            KeyCode keycode = map->modifiermap[row * map->max_keypermod + i];
            KeySym keysym = keycode ? XkbKeycodeToKeysym(w->display, keycode, 0, 0) : NoSymbol;

            rc_x11_note_modifier_key(w, keysym, 1u << row);
        }
    }
    XFreeModifiermap(map);
}


// The rc_modifier bits of an X modifier state.
static uint8_t rc_x11_modifiers(const rc_x11_window *w, uint32_t state)
{
    uint32_t modifiers = 0;

    modifiers |= (state & ShiftMask) ? RC_MODIFIER_SHIFT : 0;
    modifiers |= (state & ControlMask) ? RC_MODIFIER_CTRL : 0;
    modifiers |= (state & w->alt_mask) ? RC_MODIFIER_ALT : 0;
    modifiers |= (state & w->super_mask) ? RC_MODIFIER_SUPER : 0;
    modifiers |= (state & LockMask) ? RC_MODIFIER_CAPS_LOCK : 0;
    modifiers |= (state & w->num_lock_mask) ? RC_MODIFIER_NUM_LOCK : 0;
    return (uint8_t)modifiers;
}


// The rc_modifier bit a modifier key holds, or 0 for any other key.
static uint8_t rc_x11_modifier_held_by(rc_scancode scancode)
{
    switch (scancode) {
        case RC_SCANCODE_LEFT_SHIFT:
        case RC_SCANCODE_RIGHT_SHIFT:
            return RC_MODIFIER_SHIFT;
        case RC_SCANCODE_LEFT_CTRL:
        case RC_SCANCODE_RIGHT_CTRL:
            return RC_MODIFIER_CTRL;
        case RC_SCANCODE_LEFT_ALT:
        case RC_SCANCODE_RIGHT_ALT:
            return RC_MODIFIER_ALT;
        case RC_SCANCODE_LEFT_SUPER:
        case RC_SCANCODE_RIGHT_SUPER:
            return RC_MODIFIER_SUPER;
        default:
            return 0;
    }
}


// The held rc_modifier bits of the keys we have seen go down and not come up.
static uint8_t rc_x11_modifiers_held(const rc_x11_window *w)
{
    uint8_t held = 0;

    for (uint32_t keycode = 0; keycode < RC_X11_KEYCODES; keycode++) {
        if (w->key_down[keycode]) {
            held |= rc_x11_modifier_held_by(rc_x11_scancode(keycode));
        }
    }
    return held;
}


// The rc_modifier bit a lock key toggles, or 0 for any other key.
static uint8_t rc_x11_lock_toggled_by(rc_scancode scancode)
{
    switch (scancode) {
        case RC_SCANCODE_CAPS_LOCK:
            return RC_MODIFIER_CAPS_LOCK;
        case RC_SCANCODE_NUM_LOCK:
            return RC_MODIFIER_NUM_LOCK;
        default:
            return 0;
    }
}


// modifiers with a modifier key's own press or release applied. Released, its bit still counts if
// the key on the other side is down.
static uint8_t rc_x11_apply_modifier_key(const rc_x11_window *w, uint8_t modifiers, rc_scancode scancode, bool down)
{
    uint8_t held = rc_x11_modifier_held_by(scancode);

    if (held == 0) {
        return modifiers;
    }

    if (down) {
        return (uint8_t)(modifiers | held);
    }

    return (uint8_t)((modifiers & ~held) | (rc_x11_modifiers_held(w) & held));
}


// modifiers with a lock key's own press or release applied. A lock toggles on its press, as on
// every other platform. (X turns a lock off on the second release instead, so that release still
// reports it on: it keeps the press's.)
static uint8_t rc_x11_apply_lock_key(const rc_x11_window *w, uint8_t modifiers, rc_scancode scancode, bool down)
{
    uint8_t lock = rc_x11_lock_toggled_by(scancode);

    if (lock == 0) {
        return modifiers;
    }

    if (down) {
        return (uint8_t)(modifiers ^ lock);
    }

    return (uint8_t)((modifiers & ~lock) | (w->modifiers & lock));
}


// The modifiers after a key event. X gives the state from before it, so a modifier key's own press
// or release is applied here.
static uint8_t rc_x11_modifiers_after(const rc_x11_window *w, const XKeyEvent *xkey, bool down)
{
    rc_scancode scancode = rc_x11_scancode(xkey->keycode);
    uint8_t modifiers = rc_x11_apply_modifier_key(w, rc_x11_modifiers(w, xkey->state), scancode, down);

    return rc_x11_apply_lock_key(w, modifiers, scancode, down);
}


// Pass event to the app.
static void rc_x11_send(rc_app_loop *loop, rc_app_event event)
{
    rc_app_loop_event(loop, &event);
}


// Give the window a UTF-8 title.
static void rc_x11_set_title(rc_x11_window *w, rc_str title)
{
    Atom net_wm_name = XInternAtom(w->display, "_NET_WM_NAME", False);
    Atom utf8_string = XInternAtom(w->display, "UTF8_STRING", False);
    const unsigned char *text = (const unsigned char *)title.data;

    // _NET_WM_NAME is what window managers show; WM_NAME is the old fallback
    XChangeProperty(w->display, w->window, net_wm_name, utf8_string, 8, PropModeReplace, text, (int)title.len);
    XChangeProperty(w->display, w->window, XA_WM_NAME, XA_STRING, 8, PropModeReplace, text, (int)title.len);
}


// Make the counter the window manager watches for frames drawn at a new size, and tell it where
// the counter is. Without the sync extension, the counter is None.
static void rc_x11_make_sync_counter(rc_x11_window *w)
{
    int event_base = 0;
    int error_base = 0;
    int major = 0;
    int minor = 0;
    XSyncValue zero = {0};

    if (!XSyncQueryExtension(w->display, &event_base, &error_base) || !XSyncInitialize(w->display, &major, &minor)) {
        w->sync_counter = None;
        return;
    }

    w->sync_counter = XSyncCreateCounter(w->display, zero);

    // Xlib takes a property of 32-bit items as longs
    long counter = (long)w->sync_counter;
    Atom property = XInternAtom(w->display, "_NET_WM_SYNC_REQUEST_COUNTER", False);

    XChangeProperty(w->display, w->window, property, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&counter, 1);
}


// Tell the window manager which of its messages we take: to be told when the close button is
// pressed, rather than have the connection cut, and if we have a counter, to sync with it.
static void rc_x11_set_protocols(rc_x11_window *w)
{
    w->wm_protocols = XInternAtom(w->display, "WM_PROTOCOLS", False);
    w->wm_state = XInternAtom(w->display, "WM_STATE", False);
    w->wm_delete_window = XInternAtom(w->display, "WM_DELETE_WINDOW", False);
    w->net_wm_sync_request = XInternAtom(w->display, "_NET_WM_SYNC_REQUEST", False);

    Atom protocols[2] = {w->wm_delete_window, w->net_wm_sync_request};

    XSetWMProtocols(w->display, w->window, protocols, w->sync_counter != None ? 2 : 1);
}


// The size desc asks the window to be made at: the default for a side given as 0, and no smaller
// than its least size.
static rc_vec2i rc_x11_initial_size(const rc_app_desc *desc)
{
    rc_vec2i size = rc_vec2i_make(desc->size.x ? desc->size.x : RC_X11_DEFAULT_WIDTH, desc->size.y ? desc->size.y : RC_X11_DEFAULT_HEIGHT);

    RC_ASSERT(desc->size.x >= 0 && desc->size.y >= 0 && desc->min_size.x >= 0 && desc->min_size.y >= 0);
    return rc_vec2i_component_max(size, desc->min_size);
}


// Ask the window manager to keep the window no smaller than min_size, unless that is 0.
static void rc_x11_set_min_size(rc_x11_window *w, rc_vec2i min_size)
{
    if (min_size.x == 0 && min_size.y == 0) {
        return;
    }

    XSizeHints hints = {
        .flags = PMinSize,
        .min_width = rc_max_i32(min_size.x, 1),
        .min_height = rc_max_i32(min_size.y, 1)
    };

    XSetWMNormalHints(w->display, w->window, &hints);
}


// Make the window on the open display, with its title, asking for the events we handle.
static void rc_x11_create_window(rc_x11_window *w, const rc_app_desc *desc)
{
    int screen = DefaultScreen(w->display);
    rc_vec2i size = rc_x11_initial_size(desc);

    // With no background, the server doesn't fill the window with one whenever it is resized or
    // uncovered, which would show between then and our next frame; and what it holds stays where
    // it was on a resize, rather than being thrown away
    XSetWindowAttributes attributes = {
        .background_pixmap = None,
        .bit_gravity = NorthWestGravity,
        .event_mask = RC_X11_EVENT_MASK
    };

    w->window = XCreateWindow(w->display, RootWindow(w->display, screen), 0, 0, (unsigned int)size.x, (unsigned int)size.y, 0,
                              CopyFromParent, InputOutput, CopyFromParent, CWBackPixmap | CWBitGravity | CWEventMask, &attributes);
    w->size = size;
    rc_x11_set_min_size(w, desc->min_size);
    if (!rc_str_is_empty(desc->title)) {
        rc_x11_set_title(w, desc->title);
    }

    rc_x11_make_sync_counter(w);
    rc_x11_set_protocols(w);
}


// Open an input method and our context in it, where the display has one. It applies the layout,
// dead keys and compose to make text, in the locale's character set; a program that never chose
// one runs in "C", so we take the user's. Without an input method, text falls back to Latin-1.
static void rc_x11_open_input_method(rc_x11_window *w)
{
    if (rc_str_is_equal(rc_str_from_cstr(setlocale(LC_CTYPE, NULL)), RC_STR("C"))) {
        setlocale(LC_CTYPE, "");
    }

    XSetLocaleModifiers("");
    w->im = XOpenIM(w->display, NULL, NULL, NULL);
    if (w->im) {
        w->ic = XCreateIC(w->im, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, w->window,
                          XNFocusWindow, w->window, NULL);
    }
}


// Ask for the events the input method needs as well as ours.
static void rc_x11_select_input_method_events(rc_x11_window *w)
{
    long im_events = 0;

    XGetICValues(w->ic, XNFilterEvents, &im_events, NULL);
    XSelectInput(w->display, w->window, RC_X11_EVENT_MASK | im_events);
}


// Open the display and show the window. False if there is no display to open.
static bool rc_x11_open(rc_x11_window *w, const rc_app_desc *desc)
{
    w->display = XOpenDisplay(NULL);
    if (!w->display) {
        return false;
    }

    rc_x11_create_window(w, desc);

    // A held key then repeats as presses alone, with no releases in between. Where the server
    // cannot do that, rc_x11_handle_key_release spots the pairs instead.
    XkbSetDetectableAutoRepeat(w->display, True, NULL);
    rc_x11_open_input_method(w);
    rc_x11_read_modifier_masks(w);
    if (w->ic) {
        rc_x11_select_input_method_events(w);
    }

    XMapWindow(w->display, w->window);
    XFlush(w->display);
    return true;
}


// Destroy the window and close the display.
static void rc_x11_close(rc_x11_window *w)
{
    if (w->ic) {
        XDestroyIC(w->ic);
    }

    if (w->im) {
        XCloseIM(w->im);
    }

    if (w->sync_counter != None) {
        XSyncDestroyCounter(w->display, w->sync_counter);
    }

    XDestroyWindow(w->display, w->window);
    XCloseDisplay(w->display);
}


// What a key press types, as XLookupString or Xutf8LookupString look it up.
typedef struct rc_x11_typed {
    char text[64];
    int len;
    KeySym keysym;
    Status status;
} rc_x11_typed;


// What a key press types through the input method, as UTF-8.
static rc_x11_typed rc_x11_lookup_utf8(XIC ic, XKeyEvent *xkey)
{
    rc_x11_typed typed = {.keysym = NoSymbol, .status = XLookupNone};

    typed.len = Xutf8LookupString(ic, xkey, typed.text, (int)sizeof typed.text, &typed.keysym, &typed.status);
    return typed;
}


// What a key press types with no input method: Latin-1 text, whose bytes are their own code points.
static rc_x11_typed rc_x11_lookup_latin1(XKeyEvent *xkey)
{
    rc_x11_typed typed = {.keysym = NoSymbol, .status = XLookupNone};

    typed.len = XLookupString(xkey, typed.text, (int)sizeof typed.text, &typed.keysym, NULL);
    typed.status = typed.len > 0 ? XLookupBoth : XLookupKeySym;
    return typed;
}


// The editing key a lookup found, or 0.
static uint32_t rc_x11_typed_editing_key(const rc_x11_typed *typed)
{
    if (typed->status != XLookupKeySym && typed->status != XLookupBoth) {
        return 0;
    }

    return rc_x11_editing_key(typed->keysym);
}


// The character at byte i of a lookup's text, which is UTF-8, or Latin-1 if not utf8.
static rc_x11_char rc_x11_typed_char(const rc_x11_typed *typed, uint32_t i, bool utf8)
{
    const unsigned char *bytes = (const unsigned char *)typed->text;

    if (!utf8) {
        return (rc_x11_char) {.codepoint = bytes[i], .size = 1};
    }

    return rc_x11_decode_utf8(bytes + i, (uint32_t)typed->len - i);
}


// Send a char event for each character of a lookup's text: compose can type more than one at once.
static void rc_x11_send_text(const rc_x11_typed *typed, bool utf8, uint8_t modifiers, rc_app_loop *loop)
{
    uint32_t i = 0;

    while (i < (uint32_t)typed->len) {
        rc_x11_char c = rc_x11_typed_char(typed, i, utf8);

        if (rc_app_is_text(c.codepoint)) {
            rc_x11_send(loop, (rc_app_event) {.type = RC_APP_EVENT_TYPE_CHAR, .modifiers = modifiers, .codepoint = c.codepoint});
        }

        i += c.size;
    }
}


// Send the char events a key press types: an editing key, or text. Text with ctrl or super held is
// a hotkey, not typing, so gives none.
static void rc_x11_send_typing(rc_x11_window *w, XKeyEvent *xkey, uint8_t modifiers, rc_app_loop *loop)
{
    rc_x11_typed typed = w->ic ? rc_x11_lookup_utf8(w->ic, xkey) : rc_x11_lookup_latin1(xkey);
    uint32_t editing_key = rc_x11_typed_editing_key(&typed);

    if (editing_key != 0) {
        rc_x11_send(loop, (rc_app_event) {.type = RC_APP_EVENT_TYPE_CHAR, .modifiers = modifiers, .codepoint = editing_key});
        return;
    }

    if ((modifiers & (RC_MODIFIER_CTRL | RC_MODIFIER_SUPER)) != 0) {
        return;
    }

    if (typed.status != XLookupChars && typed.status != XLookupBoth) {
        return;
    }

    rc_x11_send_text(&typed, w->ic != NULL, modifiers, loop);
}


// Send a key event for xkey.
static void rc_x11_send_key(rc_x11_window *w, const XKeyEvent *xkey, uint8_t type, uint8_t modifiers, rc_app_loop *loop)
{
    w->modifiers = modifiers;
    rc_x11_send(loop, (rc_app_event) {
        .type = type,
        .modifiers = modifiers,
        .scancode = (uint16_t)rc_x11_scancode(xkey->keycode),
        .key = rc_x11_keycode(w, xkey)
    });
}


// True if a key event is one the input method kept and has now handed back, having no use for it, as
// ibus does with most. We have seen it already. It has the time it had then, and the same key may
// have been kept again since, so any time up to the last one kept will do. filtered says the input
// method has kept this one, which kept then remembers.
static bool rc_x11_is_handed_back(rc_x11_kept_events *kept, const XKeyEvent *xkey, bool filtered)
{
    uint32_t keycode = xkey->keycode;
    uint32_t time = (uint32_t)xkey->time;

    if (keycode >= RC_X11_KEYCODES) {
        return false;
    }

    if (filtered) {
        kept->any[keycode] = true;
        kept->time[keycode] = time;
        return false;
    }

    // Times wrap around every 49 days
    return kept->any[keycode] && (int32_t)(time - kept->time[keycode]) <= 0;
}


// Send a key press: a key down if the key was up, and a key repeat if it was already down.
static void rc_x11_send_key_press(rc_x11_window *w, const XKeyEvent *xkey, uint8_t modifiers, rc_app_loop *loop)
{
    uint32_t keycode = xkey->keycode;
    bool repeat = keycode < RC_X11_KEYCODES && w->key_down[keycode];

    if (keycode < RC_X11_KEYCODES) {
        w->key_down[keycode] = true;
    }

    rc_x11_send_key(w, xkey, repeat ? RC_APP_EVENT_TYPE_KEY_REPEAT : RC_APP_EVENT_TYPE_KEY_DOWN, modifiers, loop);
}


// A key press: the key going down, then what it types. filtered says the input method kept the
// press for itself, so it types nothing yet. If it hands the press back, that is when it types. Text
// it has composed itself (from a dead key, say) comes as a press of keycode 0, which is no key.
static void rc_x11_handle_key_press(rc_x11_window *w, XKeyEvent *xkey, bool filtered, rc_app_loop *loop)
{
    uint8_t modifiers = rc_x11_modifiers_after(w, xkey, true);

    if (xkey->keycode != 0 && !rc_x11_is_handed_back(&w->kept_presses, xkey, filtered)) {
        rc_x11_send_key_press(w, xkey, modifiers, loop);
    }

    if (!filtered) {
        rc_x11_send_typing(w, xkey, modifiers, loop);
    }
}


// True if a key release is half of a repeat: without detectable auto-repeat, each repeat is a
// release then a press of the same key at the same time.
static bool rc_x11_release_is_repeat(const rc_x11_window *w, const XKeyEvent *xkey)
{
    XEvent next = {0};

    if (XEventsQueued(w->display, QueuedAfterReading) <= 0) {
        return false;
    }

    XPeekEvent(w->display, &next);
    if (next.type != KeyPress) {
        return false;
    }

    return next.xkey.keycode == xkey->keycode && next.xkey.time == xkey->time;
}


// A key release: a key up if the key was down. filtered says the input method kept the release for
// itself.
static void rc_x11_handle_key_release(rc_x11_window *w, const XKeyEvent *xkey, bool filtered, rc_app_loop *loop)
{
    uint32_t keycode = xkey->keycode;

    if (rc_x11_is_handed_back(&w->kept_releases, xkey, filtered)) {
        return;
    }

    // A repeat's release is dropped, and its press counts as a repeat: the key is still down
    if (rc_x11_release_is_repeat(w, xkey)) {
        return;
    }

    if (keycode < RC_X11_KEYCODES && w->key_down[keycode]) {
        w->key_down[keycode] = false;
        rc_x11_send_key(w, xkey, RC_APP_EVENT_TYPE_KEY_UP, rc_x11_modifiers_after(w, xkey, false), loop);
    }
}


// Send the key up of a key already marked up, which we will not see released. With no X event to
// read the state from, the locks stay as they were, and the held modifiers are the keys still down.
static void rc_x11_send_lost_key_up(rc_x11_window *w, uint32_t keycode, rc_app_loop *loop)
{
    XKeyEvent xkey = {.display = w->display, .keycode = keycode, .state = 0};
    uint8_t locks = w->modifiers & (RC_MODIFIER_CAPS_LOCK | RC_MODIFIER_NUM_LOCK);
    uint8_t modifiers = (uint8_t)(locks | rc_x11_modifiers_held(w));

    rc_x11_send_key(w, &xkey, RC_APP_EVENT_TYPE_KEY_UP, modifiers, loop);
}


// Losing the keyboard: every key still down gets its key up, since we will not see it released.
static void rc_x11_release_all_keys(rc_x11_window *w, rc_app_loop *loop)
{
    for (uint32_t keycode = 0; keycode < RC_X11_KEYCODES; keycode++) {
        if (!w->key_down[keycode]) {
            continue;
        }

        w->key_down[keycode] = false;
        rc_x11_send_lost_key_up(w, keycode, loop);
    }
}


// The window is now size: if that is new, it needs drawing again.
static void rc_x11_resize(rc_x11_window *w, rc_vec2i size, rc_app_loop *loop)
{
    if (!rc_vec2i_is_equal(size, w->size)) {
        w->size = size;
        rc_app_loop_redraw(loop);
    }
}


// The window has been configured: if the window manager is waiting for the frame that follows, a
// frame is drawn at once, whether or not the size changed, and the counter set after it.
static void rc_x11_configured(rc_x11_window *w, rc_vec2i size, rc_app_loop *loop)
{
    rc_x11_resize(w, size, loop);
    if (w->sync_requested) {
        w->sync_requested = false;
        w->sync_due = true;
        rc_app_loop_redraw(loop);
    }
}


// Handle a message from the window manager: the close button, or a request to sync, which comes
// before the ConfigureNotify of a resize it is making. It freezes the window's updates until the
// counter reaches the value the message gives,
// which we set once a frame follows that ConfigureNotify.
static void rc_x11_handle_message(rc_x11_window *w, const XClientMessageEvent *message)
{
    Atom protocol = (Atom)message->data.l[0];

    if (message->message_type != w->wm_protocols) {
        return;
    }

    if (protocol == w->wm_delete_window) {
        w->close_requested = true;
    }
    else if (protocol == w->net_wm_sync_request && w->sync_counter != None) {
        XSyncIntsToValue(&w->sync_value, (unsigned int)message->data.l[2], (int)message->data.l[3]);
        w->sync_requested = true;
    }
}


// ---- the mouse ----

// The mouse button X calls button: 1 to 3 left, middle and right, 8 and 9 back and forward. 4 to 7
// are the wheel, and others have no rc_mouse_button.
static rc_mouse_button rc_x11_mouse_button(unsigned int button)
{
    switch (button) {
        case Button1:
            return RC_MOUSE_BUTTON_LEFT;
        case Button2:
            return RC_MOUSE_BUTTON_MIDDLE;
        case Button3:
            return RC_MOUSE_BUTTON_RIGHT;
        case 8:
            return RC_MOUSE_BUTTON_BACK;
        case 9:
            return RC_MOUSE_BUTTON_FORWARD;
        default:
            return RC_MOUSE_BUTTON_NONE;
    }
}


// The wheel's turn that X button 4 to 7 stands for, a click up, down, left or right; or none for
// another button.
static rc_vec2f rc_x11_wheel(unsigned int button)
{
    switch (button) {
        case Button4:
            return rc_vec2f_make(0.0f, -1.0f);
        case Button5:
            return rc_vec2f_make(0.0f, 1.0f);
        case 6:
            return rc_vec2f_make(-1.0f, 0.0f);
        case 7:
            return rc_vec2f_make(1.0f, 0.0f);
        default:
            return rc_vec2f_make_zero();
    }
}


// A button went down or came up: a mouse button, or the wheel, which X gives as a press of buttons
// 4 to 7 (and their releases, which say nothing more).
static void rc_x11_handle_button(rc_x11_window *w, const XButtonEvent *xbutton, rc_app_loop *loop)
{
    bool down = xbutton->type == ButtonPress;
    rc_mouse_button button = rc_x11_mouse_button(xbutton->button);
    rc_vec2f wheel = rc_x11_wheel(xbutton->button);
    uint8_t modifiers = rc_x11_modifiers(w, xbutton->state);

    if (button != RC_MOUSE_BUTTON_NONE) {
        rc_x11_send(loop, (rc_app_event) {
            .type = down ? RC_APP_EVENT_TYPE_MOUSE_DOWN : RC_APP_EVENT_TYPE_MOUSE_UP,
            .button = (uint8_t)button,
            .position = rc_vec2i_make(xbutton->x, xbutton->y),
            .modifiers = modifiers
        });
    }
    else if (down && !rc_vec2f_is_equal(wheel, rc_vec2f_make_zero())) {
        rc_x11_send(loop, (rc_app_event) {.type = RC_APP_EVENT_TYPE_MOUSE_WHEEL, .wheel = wheel, .modifiers = modifiers});
    }
}


// The mouse came over the window or left it, as far as the window can tell: a grab elsewhere (a
// menu, say) takes it away as much as moving off does. Told only when that changes.
static void rc_x11_handle_crossing(rc_x11_window *w, const XCrossingEvent *xcrossing, rc_app_loop *loop)
{
    bool inside = xcrossing->type == EnterNotify;

    if (inside == w->pointer_inside) {
        return;
    }

    w->pointer_inside = inside;
    rc_x11_send(loop, (rc_app_event) {.type = inside ? RC_APP_EVENT_TYPE_MOUSE_ENTER : RC_APP_EVENT_TYPE_MOUSE_LEAVE});
}


// ---- the window ----

// True if xfocus is the window itself gaining or losing the keyboard. A grab beginning or ending
// (the window manager's, say) is not, nor is focus moving within the window, nor the pointer's
// part in focus that follows it; a change made while a grab is on (switching windows) is.
static bool rc_x11_is_focus_change(const XFocusChangeEvent *xfocus)
{
    if (xfocus->mode == NotifyGrab || xfocus->mode == NotifyUngrab) {
        return false;
    }

    return xfocus->detail != NotifyInferior && xfocus->detail != NotifyPointer;
}


// Tell the app the window has the keyboard, or not, if that is news.
static void rc_x11_set_focused(rc_x11_window *w, bool focused, rc_app_loop *loop)
{
    if (focused == w->focused) {
        return;
    }

    w->focused = focused;
    rc_x11_send(loop, (rc_app_event) {.type = focused ? RC_APP_EVENT_TYPE_FOCUS_GAINED : RC_APP_EVENT_TYPE_FOCUS_LOST});
}


// The window gained the keyboard.
static void rc_x11_handle_focus_in(rc_x11_window *w, const XFocusChangeEvent *xfocus, rc_app_loop *loop)
{
    if (w->ic) {
        XSetICFocus(w->ic);
    }

    if (rc_x11_is_focus_change(xfocus)) {
        rc_x11_set_focused(w, true, loop);
    }
}


// The window lost the keyboard: every key held gets its key up, which we will not see, and then
// the app hears of it.
static void rc_x11_handle_focus_out(rc_x11_window *w, const XFocusChangeEvent *xfocus, rc_app_loop *loop)
{
    if (w->ic) {
        XUnsetICFocus(w->ic);
    }

    rc_x11_release_all_keys(w, loop);
    if (rc_x11_is_focus_change(xfocus)) {
        rc_x11_set_focused(w, false, loop);
    }
}


// The state the window manager has the window in, from its WM_STATE (the state, as a long, then
// the icon window): NormalState, IconicState or WithdrawnState, or -1 if it has none.
static long rc_x11_wm_state(const rc_x11_window *w)
{
    Atom type = None;
    int format = 0;
    unsigned long count = 0;
    unsigned long after = 0;
    unsigned char *data = NULL;
    int read = XGetWindowProperty(w->display, w->window, w->wm_state, 0, 1, False, w->wm_state, &type, &format, &count, &after, &data);

    if (read != Success || !data) {
        return -1;
    }

    // Xlib gives 32-bit items as longs
    long state = format == 32 && count == 1 ? *(const long *)(const void *)data : -1;

    XFree(data);
    return state;
}


// Tell the app if the window has come into view or gone out of it, now that it is mapped or not,
// minimised or not. Coming into view brings a render, as being shown always does.
static void rc_x11_update_view(rc_x11_window *w, rc_app_loop *loop)
{
    bool in_view = w->mapped && !w->iconic;

    if (in_view == w->in_view) {
        return;
    }

    w->in_view = in_view;
    rc_x11_send(loop, (rc_app_event) {.type = in_view ? RC_APP_EVENT_TYPE_SHOWN : RC_APP_EVENT_TYPE_HIDDEN});
}


// Handle an event. filtered says the input method kept it for itself.
static void rc_x11_handle_event(rc_x11_window *w, XEvent *xevent, bool filtered, rc_app_loop *loop)
{
    switch (xevent->type) {
        case KeyPress:
            rc_x11_handle_key_press(w, &xevent->xkey, filtered, loop);
            break;

        case KeyRelease:
            rc_x11_handle_key_release(w, &xevent->xkey, filtered, loop);
            break;

        case ButtonPress:
        case ButtonRelease:
            rc_x11_handle_button(w, &xevent->xbutton, loop);
            break;

        case MotionNotify:
            rc_x11_send(loop, (rc_app_event) {
                .type = RC_APP_EVENT_TYPE_MOUSE_MOVE,
                .position = rc_vec2i_make(xevent->xmotion.x, xevent->xmotion.y),
                .modifiers = rc_x11_modifiers(w, xevent->xmotion.state)
            });
            break;

        case EnterNotify:
        case LeaveNotify:
            rc_x11_handle_crossing(w, &xevent->xcrossing, loop);
            break;

        case MapNotify:
        case UnmapNotify:
            w->mapped = xevent->type == MapNotify;
            rc_x11_update_view(w, loop);
            break;

        case PropertyNotify:
            if (xevent->xproperty.atom == w->wm_state) {
                w->iconic = rc_x11_wm_state(w) == IconicState;
                rc_x11_update_view(w, loop);
            }

            break;

        case Expose:
            // The last of a run of exposes for the window's parts
            if (xevent->xexpose.count == 0) {
                rc_app_loop_redraw(loop);
            }

            break;

        case ConfigureNotify:
            rc_x11_configured(w, rc_vec2i_make(xevent->xconfigure.width, xevent->xconfigure.height), loop);
            break;

        case FocusIn:
            rc_x11_handle_focus_in(w, &xevent->xfocus, loop);
            break;

        case FocusOut:
            rc_x11_handle_focus_out(w, &xevent->xfocus, loop);
            break;

        case MappingNotify:
            // The keyboard's mapping changed: Xlib's copy, and where the modifiers are
            XRefreshKeyboardMapping(&xevent->xmapping);
            rc_x11_read_modifier_masks(w);
            break;

        case ClientMessage:
            rc_x11_handle_message(w, &xevent->xclient);
            break;

        default:
            break;
    }
}


// Take the next event off the queue, waiting for one if there is none.
static XEvent rc_x11_next_event(Display *display)
{
    XEvent xevent = {0};

    XNextEvent(display, &xevent);
    return xevent;
}


// Handle the events that have come, without waiting for more: those queued now, and no more, so
// a flood of input (a fast mouse) cannot hold off the next frame. The input method sees every
// event first, and may keep some for itself.
static void rc_x11_handle_events(rc_x11_window *w, rc_app_loop *loop)
{
    int queued = XEventsQueued(w->display, QueuedAfterReading);

    for (int i = 0; i < queued; i++) {
        XEvent xevent = rc_x11_next_event(w->display);

        // It works on a copy, as it changes the press that completes a composed character
        XEvent copy = xevent;
        bool filtered = XFilterEvent(&copy, None);

        rc_x11_handle_event(w, &xevent, filtered, loop);
    }
}


enum {
    // poll's timeout for no timeout
    RC_X11_FOREVER = -1,

    // How long after a frame that presented nothing the next may run, in nanoseconds: a refresh at
    // 60 Hz
    RC_X11_UNPRESENTED_FRAME_NS = 16666667
};

// Sleep until an event comes or timeout_ms pass (RC_X11_FOREVER: however long it takes), leaving
// any event queued. Xlib may already hold events it has read, which poll cannot see.
static void rc_x11_wait_for_event(Display *display, int timeout_ms)
{
    struct pollfd connection = {.fd = ConnectionNumber(display), .events = POLLIN};

    if (XPending(display)) {
        return;
    }

    // Interrupted by a signal, it returns early, and the loop waits again
    poll(&connection, 1, timeout_ms);
}


// A frame is over, drawn or not, and its swap queued, or the window is out of view and none will
// be drawn: if the window manager is waiting for one, tell it.
static void rc_x11_frame_done(rc_x11_window *w)
{
    if (w->sync_due) {
        XSyncSetCounter(w->display, w->sync_counter, w->sync_value);
        XFlush(w->display);
        w->sync_due = false;
    }
}


// Run a frame at now. Presenting waits for the display, which paces the loop. A frame that presents
// nothing (no gfx, or a render that drew nothing) holds the next back about as long, so it doesn't
// spin, however much input comes.
static void rc_x11_run_frame(rc_x11_window *w, rc_app_loop *loop, uint64_t now)
{
    rc_app_loop_frame(loop, now, w->size);

    bool presented = rc_gfx_present();

    rc_x11_frame_done(w);
    if (!presented) {
        w->next_frame_at = now + RC_X11_UNPRESENTED_FRAME_NS;
    }
}


// Run the frame loop until the window is closed or the app quits.
static void rc_x11_run_frames(rc_x11_window *w, rc_app_loop *loop)
{
    while (true) {
        rc_x11_handle_events(w, loop);
        if (w->close_requested || loop->quit) {
            break;
        }

        // Out of view nothing is drawn, so a window manager waiting for a frame is told at once,
        // and until an event comes there is nothing to do
        if (!w->in_view || !rc_app_loop_is_frame_due(loop)) {
            rc_x11_frame_done(w);
            rc_x11_wait_for_event(w->display, RC_X11_FOREVER);
            continue;
        }

        uint64_t now = rc_time_now_ns();

        // Rounded up to whole milliseconds, so the wait is never cut short
        if (now < w->next_frame_at) {
            rc_x11_wait_for_event(w->display, (int)((w->next_frame_at - now + 999999) / 1000000));
            continue;
        }

        rc_x11_run_frame(w, loop, now);
    }
}


const rc_x11_window *rc_x11_app_window(void)
{
    return rc_x11_open_window;
}


int32_t rc_app_run(const rc_app_desc *desc)
{
    rc_x11_window w = {0};
    rc_app_loop loop = rc_app_loop_make(desc);

    if (!rc_x11_open(&w, desc)) {
        rc_print_err(RC_STR("rc_app_run: cannot open the X display\n"));
        return 1;
    }

    rc_x11_open_window = &w;
    rc_x11_loop = &loop;
    rc_app_loop_init(&loop);
    if (!loop.quit) {
        rc_x11_run_frames(&w, &loop);
    }

    // gfx draws to the window, so goes before it
    rc_app_loop_deinit(&loop);
    rc_gfx_deinit();
    rc_x11_loop = NULL;
    rc_x11_open_window = NULL;
    rc_x11_close(&w);
    return loop.status;
}


rc_vec2i rc_app_size(void)
{
    RC_ASSERT(rc_x11_open_window);
    return rc_x11_open_window->size;
}


void rc_app_quit(int32_t status)
{
    RC_ASSERT(rc_x11_loop);
    rc_app_loop_quit(rc_x11_loop, status);
}
