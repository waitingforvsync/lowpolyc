// platform/gl_context.h
//
// Private to richc_app: an OpenGL ES 3.0 context and the app window it draws to, for the GL
// backend. Each platform implements it: EGL on X11, and WebGL2 on wasm.
//
// The backend holds the context and the window for its one device, and passes them back in. The
// fields are the platform's own handles, and {0} is none. Everything that can fail reports why
// through rc_print_err.

#ifndef RC_APP_PLATFORM_GL_CONTEXT_H_
#define RC_APP_PLATFORM_GL_CONTEXT_H_

#include "richc/macros.h"

// A GL function, as the platform looks it up; cast to the real type before calling it.
typedef void (*rc_gl_proc)(void);

typedef struct rc_gl_context {
    void *display_;  // EGLDisplay; unused on wasm
    void *config_;   // EGLConfig; unused on wasm
    void *context_;  // EGLContext, or on wasm the id of gl.js's WebGL2 context
} rc_gl_context;

// The app window, as something the context can draw to and present.
typedef struct rc_gl_window {
    void *surface_;  // EGLSurface, or on wasm the id of the canvas
} rc_gl_window;

// A context on the app window's display, current with nothing to draw to yet. None if it cannot
// be made.
rc_gl_context rc_gl_context_make(void);

// A context with no window at all, current, for tests: natively on EGL's surfaceless platform
// (Mesa's, which other vendors' EGL may also have), and on wasm the page's WebGL2 context. None,
// quietly, if there is none to be had, as there isn't under node or without EGL.
rc_gl_context rc_gl_context_make_headless(void);

// Destroy the context and zero it. Any window made from it must already be released.
void rc_gl_context_release(rc_gl_context *context);

// The GL function called name, or NULL if the context has none.
rc_gl_proc rc_gl_context_proc(const rc_gl_context *context, const char *name);

// Whether the context has the GL extension called name, as WebGL names it (EXT_color_buffer_float;
// natively GL_EXT_color_buffer_float). On wasm it is enabled too, as WebGL's are off until asked
// for.
bool rc_gl_context_enable_extension(const rc_gl_context *context, const char *name);

// The app window, made current so drawing goes to it. None if it cannot be made.
rc_gl_window rc_gl_window_make(const rc_gl_context *context);

// Stop drawing to the window and zero it.
void rc_gl_window_release(rc_gl_window *window, const rc_gl_context *context);

// Have the window show what is drawn as display-p3 if p3, or as srgb, returning whether it now
// takes what is drawn as display-p3. A canvas does where the browser has drawingBufferColorSpace
// (whether the browser then honours it can't be asked; Chrome does); a native window never does.
bool rc_gl_window_show_display_p3(rc_gl_window window, const rc_gl_context *context, bool p3);

// Show what has been drawn, waiting for the display.
void rc_gl_window_present(rc_gl_window window, const rc_gl_context *context);

#endif // RC_APP_PLATFORM_GL_CONTEXT_H_
