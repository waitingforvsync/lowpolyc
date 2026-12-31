// gfx_test.h
//
// Private to the tests: what the pixel tests of gfx share. They draw to a surface SIZE pixels wide
// and high, on a device with no window (src/gfx/headless.h), and check the pixels read back.

#ifndef RC_APP_TEST_GFX_TEST_H_
#define RC_APP_TEST_GFX_TEST_H_

#include "richc/gfx/gfx.h"
#include "richc/image/image.h"
#include "richc/test.h"

// The window's size, and the surface's
enum {
    SIZE = 64
};

// Pixels as bytes, as images hold them
static const rc_vec4f clear = {0.0f, 0.0f, 0.0f, 0.0f};
static const rc_vec4f black = {0.0f, 0.0f, 0.0f, 255.0f};
static const rc_vec4f white = {255.0f, 255.0f, 255.0f, 255.0f};
static const rc_vec4f red = {255.0f, 0.0f, 0.0f, 255.0f};
static const rc_vec4f green = {0.0f, 255.0f, 0.0f, 255.0f};
static const rc_vec4f blue = {0.0f, 0.0f, 255.0f, 255.0f};

// Finish encoder and submit what it recorded.
static inline void submit(rc_gfx_command_encoder encoder)
{
    rc_gfx_queue_submit(rc_gfx_command_encoder_finish(encoder));
}

// The pixel at (x, y) of image, as its bytes.
static inline rc_vec4f pixel(rc_image image, int32_t x, int32_t y)
{
    uint32_t colour = rc_image_get(image, rc_vec2i_make(x, y));

    return rc_vec4f_make((float)(colour & 255u), (float)(colour >> 8 & 255u), (float)(colour >> 16 & 255u), (float)(colour >> 24));
}

// actual, with each component within one of expected's taken as equal to it, so a check against
// expected allows renderers' rounding and shows actual when that isn't all.
static inline rc_vec4f within_one(rc_vec4f actual, rc_vec4f expected)
{
    float a[4] = {actual.x, actual.y, actual.z, actual.w};
    float e[4] = {expected.x, expected.y, expected.z, expected.w};

    for (uint32_t i = 0; i < 4; i++) {
        a[i] = rc_abs_f32(a[i] - e[i]) <= 1.0f ? e[i] : a[i];
    }

    return rc_vec4f_make(a[0], a[1], a[2], a[3]);
}

// Check that actual is expected, give or take one.
static inline void check_close(rc_vec4f actual, rc_vec4f expected)
{
    RC_CHECK(within_one(actual, expected), ==, expected);
}

#endif // RC_APP_TEST_GFX_TEST_H_
