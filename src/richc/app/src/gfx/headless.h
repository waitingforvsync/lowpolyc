// gfx/headless.h
//
// Private to richc_app, for its tests: the gfx device with no window, and reading back what was
// drawn. Natively the device is on EGL's surfaceless platform, and on wasm on the page's WebGL2
// context; where there is neither (no EGL, or under node), rc_gfx_init_headless fails, and the
// tests skip.
//
// Present draws to a texture standing in for the window, and returns as soon as it has, so a test
// draws a frame with the public calls, then reads the surface's texture before present, or the
// window after.

#ifndef RC_APP_GFX_HEADLESS_H_
#define RC_APP_GFX_HEADLESS_H_

#include "richc/image/image.h"

// Make the device, with no window: in its place, one of size pixels, srgb, that present draws to.
// False if there is no GL to be had, quietly, or if the GL there is lacks a function the backend
// uses, which is reported. rc_gfx_deinit releases it as it would any device.
bool rc_gfx_init_headless(rc_vec2i size);

// What the surface's texture holds this frame, as WebGPU lays it out (rows from the top) and as its
// bytes are (an sRGB view's encoded): RGBA8, in arena. All zeros if nothing has been drawn to it.
// Its format must be an 8-bit one. Call after the frame's submits, before present.
rc_image rc_gfx_read_surface(rc_arena *arena);

// What the last present showed in the window: RGBA8, rows from the top, in arena.
rc_image rc_gfx_read_window(rc_arena *arena);

#endif // RC_APP_GFX_HEADLESS_H_
