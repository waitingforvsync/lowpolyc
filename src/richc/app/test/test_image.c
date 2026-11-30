// test_image.c
//
// Tests for rc_image: making images, rows and sub-images, pixels in each format, filling, and
// copying within and between formats.

#include "richc/image/image.h"

#include "richc/test.h"

// Each test makes its images in one arena. It starts dirty, so a pixel left unwritten shows.
RC_TEST_GROUP_DATA(image) {
    rc_arena arena;
};


RC_TEST_GROUP_INIT(image, fix)
{
    fix->arena = rc_arena_make_default();
    rc_memset(rc_arena_alloc(&fix->arena, 4096), 0x5a, 4096);
    rc_arena_reset(&fix->arena);
}


RC_TEST_GROUP_DEINIT(image, fix)
{
    rc_arena_release(&fix->arena);
}


// ---- helpers ----

// A colour for pixel, different for every pixel of a small image and every channel.
static uint32_t pattern(rc_vec2i pixel)
{
    uint32_t x = (uint32_t)pixel.x;
    uint32_t y = (uint32_t)pixel.y;

    return (x * 16 + y) | (x + 100 + y * 3) << 8 | (200 - x - y) << 16 | (x * 7 + y * 11) << 24;
}


// image, with every pixel set to its pattern colour.
static rc_image painted(rc_image image)
{
    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            rc_image_set(image, rc_vec2i_make(x, y), pattern(rc_vec2i_make(x, y)));
        }
    }

    return image;
}


// True if every pixel of image is colour.
static bool is_filled(rc_image image, uint32_t colour)
{
    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            if (rc_image_get(image, rc_vec2i_make(x, y)) != colour) {
                return false;
            }
        }
    }

    return true;
}


// True if every pixel of image inside region is inside_colour, and every other outside_colour.
static bool is_filled_in(rc_image image, rc_box2i region, uint32_t inside_colour, uint32_t outside_colour)
{
    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            uint32_t expected = rc_box2i_contains_point(region, rc_vec2i_make(x, y)) ? inside_colour : outside_colour;

            if (rc_image_get(image, rc_vec2i_make(x, y)) != expected) {
                return false;
            }
        }
    }

    return true;
}


// True if a and b read the same at every pixel.
static bool reads_the_same(rc_image a, rc_image b)
{
    for (int32_t y = 0; y < a.size.y; y++) {
        for (int32_t x = 0; x < a.size.x; x++) {
            if (rc_image_get(a, rc_vec2i_make(x, y)) != rc_image_get(b, rc_vec2i_make(x, y))) {
                return false;
            }
        }
    }

    return true;
}


// ---- formats ----

RC_TEST(image, format_sizes)
{
    RC_CHECK(rc_pixel_format_bytes(RC_PIXEL_FORMAT_NONE), ==, 0u);
    RC_CHECK(rc_pixel_format_bytes(RC_PIXEL_FORMAT_R8), ==, 1u);
    RC_CHECK(rc_pixel_format_bytes(RC_PIXEL_FORMAT_RGB8), ==, 3u);
    RC_CHECK(rc_pixel_format_bytes(RC_PIXEL_FORMAT_RGBA8), ==, 4u);
}


// ---- making ----

RC_TEST_STEP(image, make_packs_the_rows, fix)
{
    rc_image grey = rc_image_make(rc_vec2i_make(5, 3), RC_PIXEL_FORMAT_R8, &fix->arena);
    rc_image rgb = rc_image_make(rc_vec2i_make(5, 3), RC_PIXEL_FORMAT_RGB8, &fix->arena);
    rc_image rgba = rc_image_make(rc_vec2i_make(5, 3), RC_PIXEL_FORMAT_RGBA8, &fix->arena);

    RC_CHECK(grey.stride, ==, 5u);
    RC_CHECK(grey.pixels.num, ==, 15u);
    RC_CHECK(rgb.stride, ==, 15u);
    RC_CHECK(rgb.pixels.num, ==, 45u);
    RC_CHECK(rgba.stride, ==, 20u);
    RC_CHECK(rgba.pixels.num, ==, 60u);
    RC_CHECK(rgba.size, ==, rc_vec2i_make(5, 3));
    RC_CHECK(rc_image_format(rgba), ==, RC_PIXEL_FORMAT_RGBA8);
}


RC_TEST_STEP(image, make_zero_clears_every_pixel, fix)
{
    rc_image image = rc_image_make_zero(rc_vec2i_make(7, 4), RC_PIXEL_FORMAT_RGB8, &fix->arena);

    RC_CHECK_TRUE(is_filled(image, 0xff000000u));
}


RC_TEST_STEP(image, an_empty_size_allocates_nothing, fix)
{
    rc_arena_mark before = rc_arena_save(&fix->arena);
    rc_image no_width = rc_image_make(rc_vec2i_make(0, 4), RC_PIXEL_FORMAT_RGBA8, &fix->arena);
    rc_image no_height = rc_image_make_zero(rc_vec2i_make(4, 0), RC_PIXEL_FORMAT_R8, &fix->arena);
    rc_arena_mark after = rc_arena_save(&fix->arena);

    RC_CHECK(no_width.pixels.num, ==, 0u);
    RC_CHECK(no_height.pixels.num, ==, 0u);
    RC_CHECK(no_height.stride, ==, 4u);
    RC_CHECK(after.top, ==, before.top);
}


// ---- pixels ----

RC_TEST_STEP(image, rgba8_keeps_every_channel, fix)
{
    rc_image image = painted(rc_image_make(rc_vec2i_make(6, 5), RC_PIXEL_FORMAT_RGBA8, &fix->arena));

    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            RC_CHECK(rc_image_get(image, rc_vec2i_make(x, y)), ==, pattern(rc_vec2i_make(x, y)));
        }
    }
}


RC_TEST_STEP(image, rgb8_reads_alpha_as_255, fix)
{
    rc_image image = painted(rc_image_make(rc_vec2i_make(6, 5), RC_PIXEL_FORMAT_RGB8, &fix->arena));

    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            uint32_t colour = pattern(rc_vec2i_make(x, y));

            RC_CHECK(rc_image_get(image, rc_vec2i_make(x, y)), ==, (colour & 0xffffffu) | 0xff000000u);
        }
    }
}


RC_TEST_STEP(image, r8_keeps_red_and_reads_as_grey, fix)
{
    rc_image image = painted(rc_image_make(rc_vec2i_make(6, 5), RC_PIXEL_FORMAT_R8, &fix->arena));

    for (int32_t y = 0; y < image.size.y; y++) {
        for (int32_t x = 0; x < image.size.x; x++) {
            uint32_t red = pattern(rc_vec2i_make(x, y)) & 0xffu;

            RC_CHECK(rc_image_get(image, rc_vec2i_make(x, y)), ==, red | red << 8 | red << 16 | 0xff000000u);
        }
    }
}


// The bytes in memory are the channels in order, as a texture upload reads them.
RC_TEST_STEP(image, pixels_are_stored_red_first, fix)
{
    rc_image image = rc_image_make(rc_vec2i_make(2, 2), RC_PIXEL_FORMAT_RGBA8, &fix->arena);

    rc_image_set(image, rc_vec2i_make(1, 1), 0x44332211u);
    RC_CHECK(rc_span_bytes_get(image.pixels, 12), ==, 0x11);
    RC_CHECK(rc_span_bytes_get(image.pixels, 13), ==, 0x22);
    RC_CHECK(rc_span_bytes_get(image.pixels, 14), ==, 0x33);
    RC_CHECK(rc_span_bytes_get(image.pixels, 15), ==, 0x44);
}


// ---- rows and sub-images ----

RC_TEST_STEP(image, a_row_is_its_pixels, fix)
{
    rc_image image = painted(rc_image_make(rc_vec2i_make(4, 3), RC_PIXEL_FORMAT_RGB8, &fix->arena));
    rc_span_bytes row = rc_image_row(image, 2);

    RC_CHECK(row.num, ==, 12u);
    RC_CHECK_TRUE(row.data == image.pixels.data + 24);
    RC_CHECK(rc_span_bytes_get(row, 3), ==, (uint8_t)pattern(rc_vec2i_make(1, 2)));
}


RC_TEST_STEP(image, a_subimage_shares_its_pixels, fix)
{
    rc_image image = rc_image_make_zero(rc_vec2i_make(8, 6), RC_PIXEL_FORMAT_RGBA8, &fix->arena);
    rc_image part = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(2, 1), rc_vec2i_make(3, 4)));

    RC_CHECK(part.size, ==, rc_vec2i_make(3, 4));
    RC_CHECK(part.stride, ==, image.stride);
    RC_CHECK_TRUE(part.pixels.data == image.pixels.data + 1 * 32 + 2 * 4);
    RC_CHECK(part.pixels.num, ==, 3u * 32 + 3 * 4);

    rc_image_set(part, rc_vec2i_make(2, 3), 0x12345678u);
    RC_CHECK(rc_image_get(image, rc_vec2i_make(4, 4)), ==, 0x12345678u);
}


RC_TEST_STEP(image, a_subimage_can_be_the_whole_image_or_none_of_it, fix)
{
    rc_image image = rc_image_make(rc_vec2i_make(8, 6), RC_PIXEL_FORMAT_R8, &fix->arena);
    rc_image whole = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make_zero(), image.size));
    rc_image none = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(8, 6), rc_vec2i_make_zero()));

    RC_CHECK_TRUE(whole.pixels.data == image.pixels.data);
    RC_CHECK(whole.pixels.num, ==, image.pixels.num);
    RC_CHECK(none.pixels.num, ==, 0u);
    RC_CHECK(none.size, ==, rc_vec2i_make_zero());
}


// The last row of a sub-image ends where its pixels do, not at the stride.
RC_TEST_STEP(image, a_subimage_at_the_bottom_right_stays_inside, fix)
{
    rc_image image = rc_image_make(rc_vec2i_make(8, 6), RC_PIXEL_FORMAT_RGB8, &fix->arena);
    rc_image part = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(5, 4), rc_vec2i_make(3, 2)));

    RC_CHECK_TRUE(part.pixels.data + part.pixels.num == image.pixels.data + image.pixels.num);
    RC_CHECK(rc_image_row(part, 1).num, ==, 9u);
}


RC_TEST_STEP(image, a_zero_width_subimage_has_empty_rows, fix)
{
    rc_image image = rc_image_make(rc_vec2i_make(8, 6), RC_PIXEL_FORMAT_RGBA8, &fix->arena);
    rc_image part = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(3, 1), rc_vec2i_make(0, 4)));

    RC_CHECK(part.size, ==, rc_vec2i_make(0, 4));
    RC_CHECK(part.pixels.num, ==, 0u);
    RC_CHECK(rc_image_row(part, 3).num, ==, 0u);
}


RC_TEST_STEP(image, a_subimage_is_clamped_to_the_image, fix)
{
    rc_image image = rc_image_make(rc_vec2i_make(8, 6), RC_PIXEL_FORMAT_R8, &fix->arena);
    rc_image part = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(5, -2), rc_vec2i_make(10, 4)));
    rc_image outside = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(20, 20), rc_vec2i_make(3, 3)));

    RC_CHECK(part.size, ==, rc_vec2i_make(3, 2));
    RC_CHECK_TRUE(part.pixels.data == image.pixels.data + 5);
    RC_CHECK(part.pixels.num, ==, 8u + 3);
    RC_CHECK(outside.size, ==, rc_vec2i_make_zero());
    RC_CHECK(outside.pixels.num, ==, 0u);
}


// ---- filling ----

RC_TEST_STEP(image, fill_sets_every_pixel, fix)
{
    rc_image rgba = rc_image_make(rc_vec2i_make(5, 4), RC_PIXEL_FORMAT_RGBA8, &fix->arena);
    rc_image rgb = rc_image_make(rc_vec2i_make(5, 4), RC_PIXEL_FORMAT_RGB8, &fix->arena);

    rc_image_fill(rgba, 0x80402010u);
    rc_image_fill(rgb, 0x80402010u);
    RC_CHECK_TRUE(is_filled(rgba, 0x80402010u));
    RC_CHECK_TRUE(is_filled(rgb, 0xff402010u));
}


RC_TEST_STEP(image, fill_stays_inside_a_subimage, fix)
{
    rc_image image = rc_image_make_zero(rc_vec2i_make(6, 5), RC_PIXEL_FORMAT_RGB8, &fix->arena);
    rc_box2i region = rc_box2i_make_pos_size(rc_vec2i_make(1, 2), rc_vec2i_make(3, 2));

    rc_image_fill(rc_image_subimage(image, region), 0xffaabbccu);
    RC_CHECK_TRUE(is_filled_in(image, region, 0xffaabbccu, 0xff000000u));
}


RC_TEST_STEP(image, fill_with_no_pixels_does_nothing, fix)
{
    rc_image image = rc_image_make_zero(rc_vec2i_make(4, 4), RC_PIXEL_FORMAT_R8, &fix->arena);

    rc_image_fill(rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(2, 0), rc_vec2i_make(0, 4))), 0xffu);
    RC_CHECK_TRUE(is_filled(image, 0xff000000u));
}


// ---- copying ----

RC_TEST_STEP(image, copy_in_the_same_format, fix)
{
    rc_image from = painted(rc_image_make(rc_vec2i_make(5, 4), RC_PIXEL_FORMAT_RGB8, &fix->arena));
    rc_image to = rc_image_make(rc_vec2i_make(5, 4), RC_PIXEL_FORMAT_RGB8, &fix->arena);

    rc_image_copy(to, from);
    RC_CHECK(rc_memcmp(to.pixels.data, from.pixels.data, from.pixels.num), ==, 0);
}


// Both sides have wider strides than their rows, and the pixels around the copy are untouched.
RC_TEST_STEP(image, copy_between_subimages, fix)
{
    rc_image from = painted(rc_image_make(rc_vec2i_make(8, 8), RC_PIXEL_FORMAT_RGBA8, &fix->arena));
    rc_image to = rc_image_make_zero(rc_vec2i_make(9, 7), RC_PIXEL_FORMAT_RGBA8, &fix->arena);
    rc_box2i region = rc_box2i_make_pos_size(rc_vec2i_make(4, 2), rc_vec2i_make(3, 4));
    rc_image from_part = rc_image_subimage(from, rc_box2i_make_pos_size(rc_vec2i_make(1, 3), rc_vec2i_make(3, 4)));
    rc_image to_part = rc_image_subimage(to, region);

    rc_image_copy(to_part, from_part);
    RC_CHECK_TRUE(reads_the_same(to_part, from_part));
    RC_CHECK(rc_image_get(to, rc_vec2i_make(3, 2)), ==, 0u);
    RC_CHECK(rc_image_get(to, rc_vec2i_make(7, 5)), ==, 0u);
    RC_CHECK(rc_image_get(to, rc_vec2i_make(4, 6)), ==, 0u);
}


RC_TEST_STEP(image, copy_from_a_subimage_packs_it, fix)
{
    rc_image image = painted(rc_image_make(rc_vec2i_make(8, 6), RC_PIXEL_FORMAT_R8, &fix->arena));
    rc_image part = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(3, 1), rc_vec2i_make(4, 3)));
    rc_image to = rc_image_make(rc_vec2i_make(4, 3), RC_PIXEL_FORMAT_R8, &fix->arena);

    rc_image_copy(to, part);
    RC_CHECK(to.stride, ==, 4u);
    RC_CHECK_TRUE(reads_the_same(to, part));
}


// Two slots of one atlas share no pixels, though their bytes interleave between rows.
RC_TEST_STEP(image, copy_between_subimages_side_by_side, fix)
{
    rc_image image = painted(rc_image_make(rc_vec2i_make(16, 8), RC_PIXEL_FORMAT_R8, &fix->arena));
    rc_image left = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(0, 0), rc_vec2i_make(4, 4)));
    rc_image right = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(8, 0), rc_vec2i_make(4, 4)));

    rc_image_copy(right, left);
    RC_CHECK_TRUE(reads_the_same(right, left));
}


RC_TEST_STEP(image, copy_with_no_width_does_nothing, fix)
{
    rc_image image = rc_image_make_zero(rc_vec2i_make(4, 4), RC_PIXEL_FORMAT_RGBA8, &fix->arena);
    rc_image from = rc_image_make(rc_vec2i_make(0, 4), RC_PIXEL_FORMAT_RGBA8, &fix->arena);
    rc_image to = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(1, 0), rc_vec2i_make(0, 4)));

    rc_image_copy(to, from);
    RC_CHECK_TRUE(is_filled(image, 0u));
}


RC_TEST_STEP(image, copy_widens_grey, fix)
{
    rc_image from = rc_image_make(rc_vec2i_make(3, 2), RC_PIXEL_FORMAT_R8, &fix->arena);
    rc_image rgb = rc_image_make(rc_vec2i_make(3, 2), RC_PIXEL_FORMAT_RGB8, &fix->arena);
    rc_image rgba = rc_image_make(rc_vec2i_make(3, 2), RC_PIXEL_FORMAT_RGBA8, &fix->arena);

    rc_image_fill(from, 0x37u);
    rc_image_copy(rgb, from);
    rc_image_copy(rgba, from);
    RC_CHECK_TRUE(is_filled(rgb, 0xff373737u));
    RC_CHECK_TRUE(is_filled(rgba, 0xff373737u));
}


RC_TEST_STEP(image, copy_narrows_to_what_the_format_holds, fix)
{
    rc_image rgba = rc_image_make(rc_vec2i_make(3, 2), RC_PIXEL_FORMAT_RGBA8, &fix->arena);
    rc_image rgb = rc_image_make(rc_vec2i_make(3, 2), RC_PIXEL_FORMAT_RGB8, &fix->arena);
    rc_image grey_from_rgba = rc_image_make(rc_vec2i_make(3, 2), RC_PIXEL_FORMAT_R8, &fix->arena);
    rc_image grey_from_rgb = rc_image_make(rc_vec2i_make(3, 2), RC_PIXEL_FORMAT_R8, &fix->arena);

    rc_image_fill(rgba, 0x40302010u);
    rc_image_copy(rgb, rgba);
    rc_image_copy(grey_from_rgba, rgba);
    rc_image_copy(grey_from_rgb, rgb);
    RC_CHECK_TRUE(is_filled(rgb, 0xff302010u));
    RC_CHECK_TRUE(is_filled(grey_from_rgba, 0xff101010u));
    RC_CHECK_TRUE(is_filled(grey_from_rgb, 0xff101010u));
}


RC_TEST_STEP(image, copy_converts_every_pixel, fix)
{
    rc_image from = painted(rc_image_make(rc_vec2i_make(7, 5), RC_PIXEL_FORMAT_RGB8, &fix->arena));
    rc_image to = rc_image_make(rc_vec2i_make(7, 5), RC_PIXEL_FORMAT_RGBA8, &fix->arena);

    rc_image_copy(to, from);
    RC_CHECK_TRUE(reads_the_same(to, from));
}


RC_TEST_STEP(image, make_copy_packs_a_subimage, fix)
{
    rc_image image = painted(rc_image_make(rc_vec2i_make(8, 6), RC_PIXEL_FORMAT_RGB8, &fix->arena));
    rc_image part = rc_image_subimage(image, rc_box2i_make_pos_size(rc_vec2i_make(2, 2), rc_vec2i_make(4, 3)));
    rc_image copy = rc_image_make_copy(part, RC_PIXEL_FORMAT_RGBA8, &fix->arena);

    RC_CHECK(copy.stride, ==, 16u);
    RC_CHECK(copy.pixels.num, ==, 48u);
    RC_CHECK_TRUE(reads_the_same(copy, part));
}


RC_TEST_STEP(image, make_copy_of_an_empty_image, fix)
{
    rc_image image = rc_image_make(rc_vec2i_make(0, 3), RC_PIXEL_FORMAT_R8, &fix->arena);
    rc_image copy = rc_image_make_copy(image, RC_PIXEL_FORMAT_RGBA8, &fix->arena);

    RC_CHECK(copy.size, ==, rc_vec2i_make(0, 3));
    RC_CHECK(copy.pixels.num, ==, 0u);
    RC_CHECK(rc_image_format(copy), ==, RC_PIXEL_FORMAT_RGBA8);
}
