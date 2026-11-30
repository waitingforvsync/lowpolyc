// image/image.h
//
// Images on the CPU: pixels in an arena, row after row from the top-left, in one of a few formats.
// This is the layout WebGPU's write_texture takes, with bytesPerRow the stride, except that WebGPU
// has no texture format for RGB8, which must be widened to RGBA8 first.
//
// An image is a value describing pixels that an arena owns. It has no release of its own: its
// pixels go when the arena is released or reset.
//
// An image's rows are stride bytes apart, which may be more than a row's pixels need: a sub-image
// is part of another image, sharing its pixels and its stride, so writing to one writes to the
// other. A sub-image's pixels run from its first pixel to the end of its last row, so between rows
// they take in its neighbours' pixels. Write to an image through its rows and pixels, never across
// its pixels as a whole. Then images that share no pixels can be written at once on different
// threads.
//
// A colour is packed in a uint32_t as r | g << 8 | b << 16 | a << 24, the bytes of an RGBA8 pixel
// read as a little-endian word. Reading a pixel widens it: R8 reads as grey, (v, v, v, 255), and
// RGB8 with alpha 255. Writing keeps what the format holds: R8 keeps red, and RGB8 drops alpha.
// Copying between formats does both.
//
// A pixel or row outside an image, or a copy between images of different sizes, is a bug, caught
// by an assert in debug builds and undefined in release.

#ifndef RC_IMAGE_IMAGE_H_
#define RC_IMAGE_IMAGE_H_

#include "richc/bytes.h"
#include "richc/math/box2i.h"

// ---- pixel formats ----

// How a pixel is laid out.
typedef enum rc_pixel_format {
    RC_PIXEL_FORMAT_NONE = 0,
    RC_PIXEL_FORMAT_R8,      // red
    RC_PIXEL_FORMAT_RGB8,    // red, green and blue
    RC_PIXEL_FORMAT_RGBA8    // red, green, blue and alpha
} rc_pixel_format;

// The size of a pixel of format in bytes, or 0 for none.
static inline uint32_t rc_pixel_format_bytes(rc_pixel_format format)
{
    static const uint8_t bytes[] = {
        [RC_PIXEL_FORMAT_NONE] = 0,
        [RC_PIXEL_FORMAT_R8] = 1,
        [RC_PIXEL_FORMAT_RGB8] = 3,
        [RC_PIXEL_FORMAT_RGBA8] = 4
    };

    RC_ASSERT((uint32_t)format < RC_COUNT(bytes));
    return bytes[format];
}


// ---- images ----

// Pixels in an arena, with what it takes to find each one.
typedef struct rc_image {
    rc_span_bytes pixels;   // from the first pixel to the end of the last row
    rc_vec2i size;
    uint32_t stride;        // bytes from the start of one row to the next
    uint8_t format;         // rc_pixel_format
} rc_image;

// The format of image's pixels.
static inline rc_pixel_format rc_image_format(rc_image image)
{
    return (rc_pixel_format)image.format;
}

// An image of size in format, with its rows packed together and its pixels not initialised. A
// size with no width or no height allocates nothing. Panics, in release too, if the image would
// take 4 GiB or more, and goes to the arena's out-of-memory handler if it can't be allocated.
rc_image rc_image_make(rc_vec2i size, rc_pixel_format format, rc_arena *arena);

// The same, with every pixel zero.
rc_image rc_image_make_zero(rc_vec2i size, rc_pixel_format format, rc_arena *arena);

// A copy of image converted to format, with its rows packed together. For a plain copy, pass the
// image's own format.
rc_image rc_image_make_copy(rc_image image, rc_pixel_format format, rc_arena *arena);

// The part of image inside region, sharing its pixels. The region is clamped to the image, so a
// region outside it gives an image with no pixels.
rc_image rc_image_subimage(rc_image image, rc_box2i region);

// The pixels of row y, from the left.
rc_span_bytes rc_image_row(rc_image image, int32_t y);

// The colour of pixel, widened as described above.
uint32_t rc_image_get(rc_image image, rc_vec2i pixel);

// Set pixel to colour, keeping what the format holds.
void rc_image_set(rc_image image, rc_vec2i pixel, uint32_t colour);

// Set every pixel to colour.
void rc_image_fill(rc_image image, uint32_t colour);

// Copy from into to, converting between their formats. They must be the same size, and must share
// no pixels; sub-images side by side in one image share none.
void rc_image_copy(rc_image to, rc_image from);

#endif // RC_IMAGE_IMAGE_H_
