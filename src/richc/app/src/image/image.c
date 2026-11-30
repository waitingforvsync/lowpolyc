// image.c
//
// Every part of an image is a range of its bytes: from the first pixel of a region to the end of
// its last row, stride bytes from row to row. A sub-image is such a range of its parent's bytes,
// and a row a range one row high. Converting between formats reads each pixel as a packed colour
// and writes as many of its bytes as the new format holds, with the reader chosen once a row.

#include "richc/image/image.h"

// ---- layout ----

// The bytes a row of width pixels of format takes. Panics if that is 4 GiB or more.
static uint32_t rc_image_row_bytes(int32_t width, rc_pixel_format format)
{
    uint32_t bytes_per_pixel = rc_pixel_format_bytes(format);

    RC_PANIC(!rc_mul_overflows((uint32_t)width, bytes_per_pixel));

    return (uint32_t)width * bytes_per_pixel;
}


// The bytes an image of size in format takes, with its rows packed together. Panics if that is
// 4 GiB or more.
static uint32_t rc_image_bytes(rc_vec2i size, rc_pixel_format format)
{
    uint32_t row_bytes = rc_image_row_bytes(size.x, format);

    RC_ASSERT(size.x >= 0 && size.y >= 0);
    RC_ASSERT(rc_pixel_format_bytes(format) > 0);
    RC_PANIC(!rc_mul_overflows(row_bytes, (uint32_t)size.y));

    return row_bytes * (uint32_t)size.y;
}


// The bytes of image from pixel min to the end of the last row of a region of size.
// The region has pixels.
static rc_span_bytes rc_image_span_of_pixels(rc_image image, rc_vec2i min, rc_vec2i size)
{
    uint32_t bytes_per_pixel = rc_pixel_format_bytes(rc_image_format(image));
    uint32_t start = (uint32_t)min.y * image.stride + (uint32_t)min.x * bytes_per_pixel;
    uint32_t length = (uint32_t)(size.y - 1) * image.stride + (uint32_t)size.x * bytes_per_pixel;

    return rc_span_bytes_subspan(image.pixels, start, start + length);
}


// The same, for a region that may have no pixels.
static rc_span_bytes rc_image_span(rc_image image, rc_vec2i min, rc_vec2i size)
{
    if (size.x == 0 || size.y == 0) {
        return (rc_span_bytes) {0};
    }

    return rc_image_span_of_pixels(image, min, size);
}


// ---- making ----

rc_image rc_image_make(rc_vec2i size, rc_pixel_format format, rc_arena *arena)
{
    return (rc_image) {
        .pixels = rc_span_bytes_make(rc_image_bytes(size, format), arena),
        .size = size,
        .stride = rc_image_row_bytes(size.x, format),
        .format = (uint8_t)format
    };
}


rc_image rc_image_make_zero(rc_vec2i size, rc_pixel_format format, rc_arena *arena)
{
    return (rc_image) {
        .pixels = rc_span_bytes_make_zero(rc_image_bytes(size, format), arena),
        .size = size,
        .stride = rc_image_row_bytes(size.x, format),
        .format = (uint8_t)format
    };
}


rc_image rc_image_make_copy(rc_image image, rc_pixel_format format, rc_arena *arena)
{
    rc_image copy = rc_image_make(image.size, format, arena);

    rc_image_copy(copy, image);
    return copy;
}


// ---- rows and parts ----

rc_image rc_image_subimage(rc_image image, rc_box2i region)
{
    rc_box2i inside = rc_box2i_intersection(rc_box2i_make_pos_size(rc_vec2i_make_zero(), image.size), region);

    return (rc_image) {
        .pixels = rc_image_span(image, rc_box2i_min(inside), rc_box2i_size(inside)),
        .size = rc_box2i_size(inside),
        .stride = image.stride,
        .format = image.format
    };
}


rc_span_bytes rc_image_row(rc_image image, int32_t y)
{
    RC_ASSERT(y >= 0 && y < image.size.y);

    return rc_image_span(image, rc_vec2i_make(0, y), rc_vec2i_make(image.size.x, 1));
}


// ---- reading and writing pixels ----

// The colour of pixel x of an R8 row, as grey.
static uint32_t rc_image_read_r8(rc_span_bytes row, uint32_t x)
{
    uint32_t value = rc_span_bytes_get(row, x);

    return (value * 0x010101u) | 0xff000000u;
}


// The colour of pixel x of an RGB8 row, with alpha 255.
static uint32_t rc_image_read_rgb8(rc_span_bytes row, uint32_t x)
{
    uint32_t red = rc_span_bytes_get(row, x * 3);
    uint32_t green = rc_span_bytes_get(row, x * 3 + 1);
    uint32_t blue = rc_span_bytes_get(row, x * 3 + 2);

    return red | green << 8 | blue << 16 | 0xff000000u;
}


// The colour of pixel x of an RGBA8 row.
static uint32_t rc_image_read_rgba8(rc_span_bytes row, uint32_t x)
{
    uint32_t red = rc_span_bytes_get(row, x * 4);
    uint32_t green = rc_span_bytes_get(row, x * 4 + 1);
    uint32_t blue = rc_span_bytes_get(row, x * 4 + 2);
    uint32_t alpha = rc_span_bytes_get(row, x * 4 + 3);

    return red | green << 8 | blue << 16 | alpha << 24;
}


// The colour of pixel x of a row in format.
static uint32_t rc_image_read(rc_span_bytes row, uint32_t x, rc_pixel_format format)
{
    switch (format) {
    case RC_PIXEL_FORMAT_R8:
        return rc_image_read_r8(row, x);
    case RC_PIXEL_FORMAT_RGB8:
        return rc_image_read_rgb8(row, x);
    case RC_PIXEL_FORMAT_RGBA8:
        return rc_image_read_rgba8(row, x);
    case RC_PIXEL_FORMAT_NONE:
        break;
    }

    RC_ASSERT(false);
    return 0;
}


// Write colour to pixel x of a row of bytes_per_pixel pixels, as many of its bytes as fit.
static void rc_image_write(rc_span_bytes row, uint32_t x, uint32_t bytes_per_pixel, uint32_t colour)
{
    for (uint32_t i = 0; i < bytes_per_pixel; i++) {
        rc_span_bytes_set(row, x * bytes_per_pixel + i, (uint8_t)(colour >> (8 * i)));
    }
}


uint32_t rc_image_get(rc_image image, rc_vec2i pixel)
{
    RC_ASSERT(pixel.x >= 0 && pixel.x < image.size.x);

    return rc_image_read(rc_image_row(image, pixel.y), (uint32_t)pixel.x, rc_image_format(image));
}


void rc_image_set(rc_image image, rc_vec2i pixel, uint32_t colour)
{
    uint32_t bytes_per_pixel = rc_pixel_format_bytes(rc_image_format(image));

    RC_ASSERT(pixel.x >= 0 && pixel.x < image.size.x);

    rc_image_write(rc_image_row(image, pixel.y), (uint32_t)pixel.x, bytes_per_pixel, colour);
}


// ---- filling ----

// Fill row with colour, in pixels of bytes_per_pixel.
static void rc_image_fill_row(rc_span_bytes row, uint32_t bytes_per_pixel, uint32_t colour)
{
    for (uint32_t offset = 0; offset < row.num; offset++) {
        rc_span_bytes_set(row, offset, (uint8_t)(colour >> (8 * (offset % bytes_per_pixel))));
    }
}


// Fill image, which has pixels, by filling its first row and copying that to the rest.
static void rc_image_fill_rows(rc_image image, uint32_t colour)
{
    rc_span_bytes first = rc_image_row(image, 0);

    rc_image_fill_row(first, rc_pixel_format_bytes(rc_image_format(image)), colour);
    for (int32_t y = 1; y < image.size.y; y++) {
        rc_memcpy(rc_image_row(image, y).data, first.data, first.num);
    }
}


void rc_image_fill(rc_image image, uint32_t colour)
{
    if (image.size.x == 0 || image.size.y == 0) {
        return;
    }

    rc_image_fill_rows(image, colour);
}


// ---- copying ----

// True if a and b share any bytes.
static bool rc_image_bytes_overlap(rc_span_bytes a, rc_span_bytes b)
{
    uintptr_t a_start = (uintptr_t)a.data;
    uintptr_t b_start = (uintptr_t)b.data;

    if (a.num == 0 || b.num == 0) {
        return false;
    }

    return a_start < b_start + b.num && b_start < a_start + a.num;
}


// True if a row of a shares bytes with a row of b. For asserts only: where the images' bytes
// overlap, it compares every pair of rows.
static bool rc_image_rows_overlap(rc_image a, rc_image b)
{
    if (!rc_image_bytes_overlap(a.pixels, b.pixels)) {
        return false;
    }

    for (int32_t a_y = 0; a_y < a.size.y; a_y++) {
        for (int32_t b_y = 0; b_y < b.size.y; b_y++) {
            if (rc_image_bytes_overlap(rc_image_row(a, a_y), rc_image_row(b, b_y))) {
                return true;
            }
        }
    }

    return false;
}


// Copy from's rows into to's, which has the same format. Only the rows and bytes both have are
// copied, so a mismatch can't write past to.
static void rc_image_copy_rows(rc_image to, rc_image from)
{
    int32_t rows = rc_min_i32(to.size.y, from.size.y);

    for (int32_t y = 0; y < rows; y++) {
        rc_span_bytes from_row = rc_image_row(from, y);
        rc_span_bytes to_row = rc_image_row(to, y);
        uint32_t bytes = from_row.num < to_row.num ? from_row.num : to_row.num;

        if (bytes == 0) {
            continue;
        }

        rc_memcpy(to_row.data, from_row.data, bytes);
    }
}


// Copy width pixels of an R8 row into a row of to_bytes pixels.
static void rc_image_convert_r8_row(rc_span_bytes to_row, uint32_t to_bytes, rc_span_bytes from_row, uint32_t width)
{
    for (uint32_t x = 0; x < width; x++) {
        rc_image_write(to_row, x, to_bytes, rc_image_read_r8(from_row, x));
    }
}


// Copy width pixels of an RGB8 row into a row of to_bytes pixels.
static void rc_image_convert_rgb8_row(rc_span_bytes to_row, uint32_t to_bytes, rc_span_bytes from_row, uint32_t width)
{
    for (uint32_t x = 0; x < width; x++) {
        rc_image_write(to_row, x, to_bytes, rc_image_read_rgb8(from_row, x));
    }
}


// Copy width pixels of an RGBA8 row into a row of to_bytes pixels.
static void rc_image_convert_rgba8_row(rc_span_bytes to_row, uint32_t to_bytes, rc_span_bytes from_row, uint32_t width)
{
    for (uint32_t x = 0; x < width; x++) {
        rc_image_write(to_row, x, to_bytes, rc_image_read_rgba8(from_row, x));
    }
}


// Copy row y of from into to, converting between their formats.
static void rc_image_convert_row(rc_image to, rc_image from, int32_t y)
{
    rc_span_bytes to_row = rc_image_row(to, y);
    rc_span_bytes from_row = rc_image_row(from, y);
    uint32_t to_bytes = rc_pixel_format_bytes(rc_image_format(to));
    uint32_t width = (uint32_t)rc_min_i32(to.size.x, from.size.x);

    switch (rc_image_format(from)) {
    case RC_PIXEL_FORMAT_R8:
        rc_image_convert_r8_row(to_row, to_bytes, from_row, width);
        return;
    case RC_PIXEL_FORMAT_RGB8:
        rc_image_convert_rgb8_row(to_row, to_bytes, from_row, width);
        return;
    case RC_PIXEL_FORMAT_RGBA8:
        rc_image_convert_rgba8_row(to_row, to_bytes, from_row, width);
        return;
    case RC_PIXEL_FORMAT_NONE:
        break;
    }

    RC_ASSERT(false);
}


void rc_image_copy(rc_image to, rc_image from)
{
    int32_t rows = rc_min_i32(to.size.y, from.size.y);

    RC_ASSERT(rc_vec2i_is_equal(to.size, from.size));
    RC_ASSERT(!rc_image_rows_overlap(to, from));

    if (to.format == from.format) {
        rc_image_copy_rows(to, from);
        return;
    }

    for (int32_t y = 0; y < rows; y++) {
        rc_image_convert_row(to, from, y);
    }
}
