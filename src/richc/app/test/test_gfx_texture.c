// test_gfx_texture.c
//
// Pixel tests for gfx's textures and samplers, on a device with no window (src/gfx/headless.h):
// what is written to a texture, or drawn to it, is what shaders read, in every format but the depth
// ones no write can reach, which are only drawn to. As in test_gfx.c, they draw to the surface and
// read its pixels back, and skip where there is no GL.
//
// Everything is drawn as one triangle covering the surface, on which a texture's u runs from left
// to right and its v from top to bottom. The points checked are at the middles of what they are in.

#include "gfx_test.h"

#include "gfx/headless.h"
#include "richc/gfx/gfx.h"
#include "richc/test.h"
#include "shaders/texture.wgsl.h"

// Pixels a quarter of the way in from each side
enum {
    LEFT = SIZE / 4,
    RIGHT = 3 * SIZE / 4,
    TOP = SIZE / 4,
    BOTTOM = 3 * SIZE / 4
};

// The bindings the shader reads textures of each kind from
enum {
    FLOATS = 1,
    UINTS = 2,
    SINTS = 3,
    DEPTHS = 4
};

// The shader's Params.
typedef struct params {
    rc_vec4f scale;
    rc_vec4f bias;
    rc_vec2f uv_scale;
    rc_vec2f uv_bias;
} params;

// Shows a texture as it is.
static const params plain = {.scale = {1.0f, 1.0f, 1.0f, 1.0f}, .uv_scale = {1.0f, 1.0f}};

static const rc_gfx_sampler_desc linear = {.mag_filter = RC_GFX_FILTER_MODE_LINEAR, .min_filter = RC_GFX_FILTER_MODE_LINEAR};

// RGBA8 texels
static const uint8_t red_texel[] = {255, 0, 0, 255};
static const uint8_t blue_texel[] = {0, 0, 255, 255};
static const uint8_t black_and_white[] = {0, 0, 0, 255, 255, 255, 255, 255};
static const uint8_t red_green_blue_white[] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};

RC_TEST_GROUP_DATA(gfx_texture) {
    rc_arena arena;
};


RC_TEST_GROUP_INIT(gfx_texture, fix)
{
    if (!rc_gfx_init_headless(rc_vec2i_make(SIZE, SIZE))) {
        rc_test_skip(RC_STR("no GL to draw with here"));
    }

    fix->arena = rc_arena_make_default();
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {.format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM});
}


RC_TEST_GROUP_DEINIT(gfx_texture, fix)
{
    rc_arena_release(&fix->arena);
    rc_gfx_deinit();
}


// ---- making things ----

// A texture of size and format, for every use its format has if drawn, or else to write and read.
static rc_gfx_texture texture_make(rc_vec2i size, uint8_t format, bool drawn)
{
    uint32_t usage = RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | RC_GFX_TEXTURE_USAGE_COPY_DST;

    return rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = {.x = size.x, .y = size.y},
        .format = format,
        .usage = drawn ? usage | RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT : usage
    });
}


// Write bytes bytes at data, rows with no gaps between them, to all of texture, which is of size.
static void write_all(rc_gfx_texture texture, rc_vec2i size, const void *data, uint32_t bytes)
{
    rc_gfx_queue_write_texture(
        (rc_gfx_texel_copy_texture_info) {.texture = texture},
        (rc_view_bytes) {.data = data, .num = bytes},
        (rc_gfx_texel_copy_buffer_layout) {.bytes_per_row = bytes / (uint32_t)size.y},
        (rc_vec3i) {.x = size.x, .y = size.y}
    );
}


// An RGBA8_UNORM texture of size holding texels, 4 bytes each.
static rc_gfx_texture rgba8_texture(rc_vec2i size, const uint8_t *texels)
{
    rc_gfx_texture texture = texture_make(size, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, false);

    write_all(texture, size, texels, (uint32_t)(size.x * size.y * 4));
    return texture;
}


// The pipeline drawing to target with the shader's entry points called vertex and fragment.
static rc_gfx_render_pipeline pipeline_for_target(rc_gfx_color_target_state target, rc_str vertex, rc_str fragment)
{
    rc_gfx_shader_module module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &texture_wgsl});
    rc_gfx_render_pipeline pipeline = rc_gfx_render_pipeline_make(&(rc_gfx_render_pipeline_desc) {
        .vertex = {.module = module, .entry_point = vertex},
        .fragment = {.module = module, .entry_point = fragment, .targets = {target}}
    });

    rc_gfx_shader_module_release(module);
    return pipeline;
}


// The same, drawing to a target of format, unblended.
static rc_gfx_render_pipeline pipeline_make(uint8_t format, rc_str vertex, rc_str fragment)
{
    return pipeline_for_target((rc_gfx_color_target_state) {.format = format}, vertex, fragment);
}


// A uniform buffer holding p.
static rc_gfx_buffer params_buffer(params p)
{
    rc_gfx_buffer buffer = rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {
        .size = sizeof(p),
        .usage = RC_GFX_BUFFER_USAGE_UNIFORM | RC_GFX_BUFFER_USAGE_COPY_DST
    });

    rc_gfx_queue_write_buffer(buffer, 0, (rc_view_bytes) {.data = (const uint8_t *)&p, .num = sizeof(p)});
    return buffer;
}


// ---- drawing ----

// How to draw a texture: the shader's fragment entry point, the binding it reads the texture from,
// and what else that needs.
typedef struct reading {
    rc_str fragment;
    uint32_t binding;
    params params;
    rc_gfx_sampler sampler;  // for an entry point that takes one, in place of the default
} reading;

// The bind group of pipeline's group 0 that reads view as r says.
static rc_gfx_bind_group texture_group(rc_gfx_render_pipeline pipeline, rc_gfx_texture_view view, const reading *r)
{
    return rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 0),
        .entries = {
            {.binding = 0, .resource = {.buffer = params_buffer(r->params)}},
            {.binding = r->binding, .resource = {.texture_view = view}}
        }
    });
}


// Draw over all of target, which is cleared first, with pipeline and groups for its groups 0 and 1,
// each none if the pipeline has no such group.
static void draw_with(rc_gfx_render_pipeline pipeline, rc_gfx_bind_group group0, rc_gfx_bind_group group1, rc_gfx_texture target)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{.view = rc_gfx_texture_view_make(target, NULL)}}
    });

    rc_gfx_render_pass_set_pipeline(pass, pipeline);
    if (!rc_gfx_bind_group_is_none(group0)) {
        rc_gfx_render_pass_set_bind_group(pass, 0, group0);
    }

    if (!rc_gfx_bind_group_is_none(group1)) {
        rc_gfx_render_pass_set_bind_group(pass, 1, group1);
    }

    rc_gfx_render_pass_draw(pass, 3, 1, 0, 0);
    rc_gfx_render_pass_end(pass);
    submit(encoder);
}


// The bind group of pipeline's group 1 with sampler at binding.
static rc_gfx_bind_group sampler_group(rc_gfx_render_pipeline pipeline, uint32_t binding, rc_gfx_sampler sampler)
{
    return rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 1),
        .entries = {{.binding = binding, .resource = {.sampler = sampler}}}
    });
}


// Draw the texture view source over all of target, of format, reading it as r says.
static void draw_to(rc_gfx_texture target, uint8_t format, rc_gfx_texture_view source, const reading *r)
{
    rc_gfx_render_pipeline pipeline = pipeline_make(format, RC_STR("vs"), r->fragment);
    bool sampled = !rc_gfx_sampler_is_none(r->sampler);
    rc_gfx_bind_group samplers = sampled ? sampler_group(pipeline, 0, r->sampler) : (rc_gfx_bind_group) {0};

    draw_with(pipeline, texture_group(pipeline, source, r), samplers, target);
}


// The surface after drawing the texture view source over all of it, as r says.
static rc_image draw(rc_gfx_texture_view source, const reading *r, rc_arena *arena)
{
    draw_to(rc_gfx_surface_current_texture(), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, source, r);
    return rc_gfx_read_surface(arena);
}


// The surface after drawing texture over all of it through a sampler made from desc, with uv scaled
// by uv_scale and then moved by uv_bias.
static rc_image draw_sampled(rc_gfx_texture texture, const rc_gfx_sampler_desc *desc, rc_vec2f uv_scale, rc_vec2f uv_bias, rc_arena *arena)
{
    reading r = {
        .fragment = RC_STR("fs_sample"),
        .binding = FLOATS,
        .params = {.scale = plain.scale, .uv_scale = uv_scale, .uv_bias = uv_bias},
        .sampler = rc_gfx_sampler_make(desc)
    };

    rc_image image = draw(rc_gfx_texture_view_make(texture, NULL), &r, arena);

    rc_gfx_sampler_release(r.sampler);
    return image;
}


// The surface after drawing view over all of it, texel by texel, with no sampler.
static rc_image draw_loaded(rc_gfx_texture_view view, rc_arena *arena)
{
    return draw(view, &(reading) {.fragment = RC_STR("fs_load"), .binding = FLOATS, .params = plain}, arena);
}


// Clear view to colour, in a pass that then does store_op.
static void clear_to(rc_gfx_texture_view view, rc_gfx_color colour, uint8_t store_op)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();

    rc_gfx_render_pass_end(rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{.view = view, .clear_value = colour, .store_op = store_op}}
    }));
    submit(encoder);
}


// ---- sampling ----

RC_TEST_STEP(gfx_texture, the_first_row_is_at_the_top, fix)
{
    rc_gfx_texture texture = rgba8_texture(rc_vec2i_make(2, 2), red_green_blue_white);
    rc_image image = draw_sampled(texture, NULL, rc_vec2f_make(1.0f, 1.0f), rc_vec2f_make(0.0f, 0.0f), &fix->arena);

    RC_CHECK(pixel(image, LEFT, TOP), ==, red);
    RC_CHECK(pixel(image, RIGHT, TOP), ==, green);
    RC_CHECK(pixel(image, LEFT, BOTTOM), ==, blue);
    RC_CHECK(pixel(image, RIGHT, BOTTOM), ==, white);
}


RC_TEST_STEP(gfx_texture, a_linear_filter_blends_and_nearest_does_not, fix)
{
    rc_gfx_texture texture = rgba8_texture(rc_vec2i_make(2, 1), black_and_white);
    rc_vec2f one = rc_vec2f_make(1.0f, 1.0f);
    rc_vec2f none = rc_vec2f_make(0.0f, 0.0f);
    rc_image nearest = draw_sampled(texture, NULL, one, none, &fix->arena);
    rc_image blended = draw_sampled(texture, &linear, one, none, &fix->arena);

    // The texels' middles are at a quarter and three quarters, so pixel 24, whose middle is at
    // 24.5 / 64, is 0.265625 of the way from one to the other
    RC_CHECK(pixel(nearest, 24, TOP), ==, black);
    RC_CHECK(pixel(nearest, 40, TOP), ==, white);
    check_close(pixel(blended, 24, TOP), rc_vec4f_make(67.7f, 67.7f, 67.7f, 255.0f));
    RC_CHECK(pixel(blended, 4, TOP), ==, black);
    RC_CHECK(pixel(blended, 60, TOP), ==, white);
}


// Check that a texture of red then blue texels along u, or along v, shown from -1 to 3, has the
// colours expected in the eight texels that covers.
static void check_wrapping(const rc_gfx_sampler_desc *desc, bool along_v, const rc_vec4f *expected, rc_arena *arena)
{
    static const uint8_t texels[] = {255, 0, 0, 255, 0, 0, 255, 255};
    rc_vec2i size = along_v ? rc_vec2i_make(1, 2) : rc_vec2i_make(2, 1);
    rc_vec2f scale = along_v ? rc_vec2f_make(1.0f, 4.0f) : rc_vec2f_make(4.0f, 1.0f);
    rc_vec2f bias = along_v ? rc_vec2f_make(0.0f, -1.0f) : rc_vec2f_make(-1.0f, 0.0f);
    rc_image image = draw_sampled(rgba8_texture(size, texels), desc, scale, bias, arena);

    for (int32_t i = 0; i < 8; i++) {
        int32_t at = 8 * i + 4;

        RC_CHECK(along_v ? pixel(image, LEFT, at) : pixel(image, at, TOP), ==, expected[i]);
    }
}


RC_TEST_STEP(gfx_texture, address_modes_wrap_each_coordinate, fix)
{
    rc_vec4f clamped[8] = {red, red, red, blue, blue, blue, blue, blue};
    rc_vec4f repeated[8] = {red, blue, red, blue, red, blue, red, blue};
    rc_vec4f mirrored[8] = {blue, red, red, blue, blue, red, red, blue};

    // The other coordinate's mode is one that would show if they were swapped
    check_wrapping(NULL, false, clamped, &fix->arena);
    check_wrapping(&(rc_gfx_sampler_desc) {.address_mode_u = RC_GFX_ADDRESS_MODE_REPEAT}, false, repeated, &fix->arena);
    check_wrapping(&(rc_gfx_sampler_desc) {.address_mode_u = RC_GFX_ADDRESS_MODE_MIRROR_REPEAT}, false, mirrored, &fix->arena);
    check_wrapping(&(rc_gfx_sampler_desc) {.address_mode_u = RC_GFX_ADDRESS_MODE_REPEAT}, true, clamped, &fix->arena);
    check_wrapping(&(rc_gfx_sampler_desc) {.address_mode_v = RC_GFX_ADDRESS_MODE_REPEAT}, true, repeated, &fix->arena);
    check_wrapping(&(rc_gfx_sampler_desc) {.address_mode_v = RC_GFX_ADDRESS_MODE_MIRROR_REPEAT}, true, mirrored, &fix->arena);
}


RC_TEST_STEP(gfx_texture, magnifying_and_minifying_filter_apart, fix)
{
    static const rc_gfx_sampler_desc mag_linear = {.mag_filter = RC_GFX_FILTER_MODE_LINEAR};
    static const rc_gfx_sampler_desc min_linear = {.min_filter = RC_GFX_FILTER_MODE_LINEAR};
    rc_vec2f one = rc_vec2f_make(1.0f, 1.0f);
    rc_vec2f none = rc_vec2f_make(0.0f, 0.0f);
    rc_gfx_texture small = rgba8_texture(rc_vec2i_make(2, 1), black_and_white);

    check_close(pixel(draw_sampled(small, &mag_linear, one, none, &fix->arena), 24, TOP), rc_vec4f_make(67.7f, 67.7f, 67.7f, 255.0f));
    RC_CHECK(pixel(draw_sampled(small, &min_linear, one, none, &fix->arena), 24, TOP), ==, black);

    // Black and white by turns, two texels to a pixel, each pixel's middle moved to a quarter of
    // the way into its second: three quarters white, or all of it
    uint8_t texels[2 * SIZE * 4];
    rc_vec2f quarter = rc_vec2f_make(0.25f / (2 * SIZE), 0.0f);

    for (uint32_t i = 0; i < SIZE; i++) {
        rc_memcpy(texels + i * sizeof(black_and_white), black_and_white, sizeof(black_and_white));
    }

    rc_gfx_texture big = rgba8_texture(rc_vec2i_make(2 * SIZE, 1), texels);

    RC_CHECK(pixel(draw_sampled(big, &mag_linear, one, quarter, &fix->arena), LEFT, TOP), ==, white);
    check_close(pixel(draw_sampled(big, &min_linear, one, quarter, &fix->arena), LEFT, TOP), rc_vec4f_make(191.0f, 191.0f, 191.0f, 255.0f));
}


RC_TEST_STEP(gfx_texture, an_anisotropic_sampler_samples, fix)
{
    static const rc_gfx_sampler_desc anisotropic = {
        .mag_filter = RC_GFX_FILTER_MODE_LINEAR,
        .min_filter = RC_GFX_FILTER_MODE_LINEAR,
        .mipmap_filter = RC_GFX_FILTER_MODE_LINEAR,
        .max_anisotropy = 16
    };
    rc_gfx_texture texture = rgba8_texture(rc_vec2i_make(1, 1), red_texel);

    // How much it helps is up to the GPU, so all we check is that it works
    RC_CHECK(pixel(draw_sampled(texture, &anisotropic, plain.uv_scale, plain.uv_bias, &fix->arena), LEFT, TOP), ==, red);
}


RC_TEST_STEP(gfx_texture, one_texture_reads_through_two_samplers_at_once, fix)
{
    rc_gfx_texture texture = rgba8_texture(rc_vec2i_make(2, 1), black_and_white);
    rc_gfx_render_pipeline pipeline = pipeline_make(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, RC_STR("vs"), RC_STR("fs_two_samplers"));
    rc_gfx_bind_group textures = rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 0),
        .entries = {{.binding = FLOATS, .resource = {.texture_view = rc_gfx_texture_view_make(texture, NULL)}}}
    });
    rc_gfx_bind_group samplers = rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 1),
        .entries = {
            {.binding = 1, .resource = {.sampler = rc_gfx_sampler_make(&linear)}},
            {.binding = 0, .resource = {.sampler = rc_gfx_sampler_make(NULL)}}
        }
    });

    draw_with(pipeline, textures, samplers, rc_gfx_surface_current_texture());

    // Nearest on the left, and linear on the right: 0.734375 of the way at 39.5 / 64
    rc_image image = rc_gfx_read_surface(&fix->arena);

    RC_CHECK(pixel(image, 24, TOP), ==, black);
    check_close(pixel(image, 39, TOP), rc_vec4f_make(187.3f, 187.3f, 187.3f, 255.0f));
}


RC_TEST_STEP(gfx_texture, both_stages_read_one_texture, fix)
{
    // Every texel is tinted by the first, whose green is half. The vertex stage loads it, and the
    // fragment stage loads it too, then samples it
    static const uint8_t texels[] = {255, 128, 0, 255, 255, 255, 255, 255};
    static const rc_str fragments[] = {RC_STR("fs_load"), RC_STR("fs_sample")};
    rc_gfx_texture_view view = rc_gfx_texture_view_make(rgba8_texture(rc_vec2i_make(2, 1), texels), NULL);
    reading r = {.binding = FLOATS, .params = plain};

    for (uint32_t i = 0; i < RC_COUNT(fragments); i++) {
        rc_gfx_render_pipeline pipeline = pipeline_make(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, RC_STR("vs_tinted"), fragments[i]);
        rc_gfx_bind_group samplers = i == 1 ? sampler_group(pipeline, 0, rc_gfx_sampler_make(NULL)) : (rc_gfx_bind_group) {0};

        draw_with(pipeline, texture_group(pipeline, view, &r), samplers, rc_gfx_surface_current_texture());

        rc_image image = rc_gfx_read_surface(&fix->arena);

        check_close(pixel(image, LEFT, TOP), rc_vec4f_make(255.0f, 64.0f, 0.0f, 255.0f));
        check_close(pixel(image, RIGHT, TOP), rc_vec4f_make(255.0f, 128.0f, 0.0f, 255.0f));
    }
}


// The surface after drawing first on its left and second on its right, scaled by scale and moved by
// offset, which are in two uniform buffers.
static rc_image draw_two(rc_gfx_texture_view first, rc_gfx_texture_view second, rc_vec4f scale, rc_vec4f offset, rc_arena *arena)
{
    rc_gfx_render_pipeline pipeline = pipeline_make(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, RC_STR("vs"), RC_STR("fs_two_textures"));
    rc_gfx_bind_group group = rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 0),
        .entries = {
            {.binding = 0, .resource = {.buffer = params_buffer((params) {.scale = scale})}},
            {.binding = 1, .resource = {.texture_view = first}},
            {.binding = 5, .resource = {.texture_view = second}},
            {.binding = 6, .resource = {.buffer = params_buffer((params) {.scale = offset})}}
        }
    });

    draw_with(pipeline, group, (rc_gfx_bind_group) {0}, rc_gfx_surface_current_texture());
    return rc_gfx_read_surface(arena);
}


RC_TEST_STEP(gfx_texture, a_group_mixes_textures_and_buffers, fix)
{
    rc_gfx_texture_view first = rc_gfx_texture_view_make(rgba8_texture(rc_vec2i_make(1, 1), red_texel), NULL);
    rc_gfx_texture_view second = rc_gfx_texture_view_make(rgba8_texture(rc_vec2i_make(1, 1), blue_texel), NULL);
    rc_vec4f scale = rc_vec4f_make(0.2f, 0.2f, 0.2f, 1.0f);
    rc_vec4f offset = rc_vec4f_make(0.0f, 0.4f, 0.0f, 0.0f);
    rc_image image = draw_two(first, second, scale, offset, &fix->arena);

    check_close(pixel(image, LEFT, TOP), rc_vec4f_make(51.0f, 102.0f, 0.0f, 255.0f));
    check_close(pixel(image, RIGHT, TOP), rc_vec4f_make(0.0f, 102.0f, 51.0f, 255.0f));
}


RC_TEST_STEP(gfx_texture, draws_in_a_pass_read_what_is_set_for_each, fix)
{
    rc_gfx_texture_view views[] = {
        rc_gfx_texture_view_make(rgba8_texture(rc_vec2i_make(1, 1), red_texel), NULL),
        rc_gfx_texture_view_make(rgba8_texture(rc_vec2i_make(1, 1), blue_texel), NULL)
    };
    rc_gfx_render_pipeline pipeline = pipeline_make(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, RC_STR("vs"), RC_STR("fs_load"));
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{.view = rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), NULL)}}
    });

    // Two draws over each other, of which the last shows
    rc_gfx_render_pass_set_pipeline(pass, pipeline);
    for (uint32_t i = 0; i < RC_COUNT(views); i++) {
        reading r = {.binding = FLOATS, .params = plain};

        rc_gfx_render_pass_set_bind_group(pass, 0, texture_group(pipeline, views[i], &r));
        rc_gfx_render_pass_draw(pass, 3, 1, 0, 0);
    }

    rc_gfx_render_pass_end(pass);
    submit(encoder);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), LEFT, TOP), ==, blue);
}


// ---- writing ----

RC_TEST_STEP(gfx_texture, a_write_follows_its_offset_and_strides, fix)
{
    // Rows of 2 RGBA8 texels, 11 bytes apart, from byte 3, with no gap after the last
    uint8_t data[3 + 11 + 8] = {0};
    rc_vec2i size = rc_vec2i_make(2, 2);
    rc_gfx_texture texture = texture_make(size, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, false);

    rc_memcpy(data + 3, red_texel, 4);
    rc_memcpy(data + 3 + 11 + 4, blue_texel, 4);
    rc_gfx_queue_write_texture(
        (rc_gfx_texel_copy_texture_info) {.texture = texture},
        (rc_view_bytes) {.data = data, .num = sizeof(data)},
        (rc_gfx_texel_copy_buffer_layout) {.offset = 3, .bytes_per_row = 11},
        (rc_vec3i) {.x = size.x, .y = size.y, .z = 1}
    );

    rc_image image = draw_loaded(rc_gfx_texture_view_make(texture, NULL), &fix->arena);

    RC_CHECK(pixel(image, LEFT, TOP), ==, red);
    RC_CHECK(pixel(image, RIGHT, TOP), ==, clear);
    RC_CHECK(pixel(image, LEFT, BOTTOM), ==, clear);
    RC_CHECK(pixel(image, RIGHT, BOTTOM), ==, blue);
}


// Write one texel, 4 bytes, to texture at (x, y).
static void write_texel(rc_gfx_texture texture, int32_t x, int32_t y, const uint8_t *texel)
{
    rc_gfx_queue_write_texture(
        (rc_gfx_texel_copy_texture_info) {.texture = texture, .origin = {.x = x, .y = y}},
        (rc_view_bytes) {.data = texel, .num = 4},
        (rc_gfx_texel_copy_buffer_layout) {0},
        (rc_vec3i) {.x = 1}
    );
}


RC_TEST_STEP(gfx_texture, a_write_of_part_keeps_the_rest, fix)
{
    rc_gfx_texture texture = texture_make(rc_vec2i_make(2, 2), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, false);

    // The rest is zeros at first, then what the first write put there
    write_texel(texture, 1, 0, red_texel);
    write_texel(texture, 0, 1, blue_texel);

    rc_image image = draw_loaded(rc_gfx_texture_view_make(texture, NULL), &fix->arena);

    RC_CHECK(pixel(image, LEFT, TOP), ==, clear);
    RC_CHECK(pixel(image, RIGHT, TOP), ==, red);
    RC_CHECK(pixel(image, LEFT, BOTTOM), ==, blue);
    RC_CHECK(pixel(image, RIGHT, BOTTOM), ==, clear);
}


RC_TEST_STEP(gfx_texture, big_writes_go_in_blocks_of_rows, fix)
{
    // 200 KB of BGRA, whose bytes are swapped a block at a time: each row its own shade of red
    enum { WIDE = 256, HIGH = 200 };
    rc_vec2i size = rc_vec2i_make(WIDE, HIGH);
    rc_gfx_texture texture = texture_make(size, RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM, false);
    uint8_t *data = rc_arena_alloc_zero(&fix->arena, WIDE * HIGH * 4);

    for (uint32_t i = 0; i < WIDE * HIGH; i++) {
        data[4 * i + 2] = (uint8_t)(i / WIDE);
        data[4 * i + 3] = 255;
    }

    write_all(texture, size, data, WIDE * HIGH * 4);

    rc_image image = draw_loaded(rc_gfx_texture_view_make(texture, NULL), &fix->arena);

    // The middle of pixel y is in the texture's row (y + 0.5) * 200 / 64
    RC_CHECK(pixel(image, LEFT, 0), ==, rc_vec4f_make(1.0f, 0.0f, 0.0f, 255.0f));
    RC_CHECK(pixel(image, LEFT, 32), ==, rc_vec4f_make(101.0f, 0.0f, 0.0f, 255.0f));
    RC_CHECK(pixel(image, RIGHT, 63), ==, rc_vec4f_make(198.0f, 0.0f, 0.0f, 255.0f));
}


RC_TEST_STEP(gfx_texture, a_write_is_seen_by_submits_after_it_only, fix)
{
    rc_gfx_texture texture = rgba8_texture(rc_vec2i_make(1, 1), red_texel);
    rc_gfx_texture copy = texture_make(rc_vec2i_make(1, 1), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    reading r = {.fragment = RC_STR("fs_load"), .binding = FLOATS, .params = plain};

    draw_to(copy, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, rc_gfx_texture_view_make(texture, NULL), &r);
    write_texel(texture, 0, 0, blue_texel);
    RC_CHECK(pixel(draw_loaded(rc_gfx_texture_view_make(copy, NULL), &fix->arena), LEFT, TOP), ==, red);
    RC_CHECK(pixel(draw_loaded(rc_gfx_texture_view_make(texture, NULL), &fix->arena), LEFT, TOP), ==, blue);
}


// ---- what is undefined ----

RC_TEST_STEP(gfx_texture, a_new_texture_reads_as_zeros, fix)
{
    static const uint8_t formats[] = {
        RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        RC_GFX_TEXTURE_FORMAT_RGBA8_SNORM,
        RC_GFX_TEXTURE_FORMAT_RGBA32_FLOAT,
        RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS
    };

    for (uint32_t i = 0; i < RC_COUNT(formats); i++) {
        bool depth = formats[i] == RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS;
        rc_gfx_texture texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
            .size = {.x = 300, .y = 200},
            .format = formats[i],
            .usage = RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | (depth ? RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT : 0)
        });
        rc_image image = draw_loaded(rc_gfx_texture_view_make(texture, NULL), &fix->arena);

        // Depth reads as (depth, 0, 0, 1)
        RC_CHECK(pixel(image, LEFT, TOP), ==, depth ? black : clear);
        RC_CHECK(pixel(image, RIGHT, BOTTOM), ==, depth ? black : clear);
    }
}


RC_TEST_STEP(gfx_texture, a_discarded_texture_reads_as_zeros, fix)
{
    rc_gfx_texture texture = texture_make(rc_vec2i_make(4, 4), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    rc_gfx_texture_view view = rc_gfx_texture_view_make(texture, NULL);

    clear_to(view, (rc_gfx_color) {1.0f, 0.0f, 0.0f, 1.0f}, RC_GFX_STORE_OP_STORE);
    RC_CHECK(pixel(draw_loaded(view, &fix->arena), LEFT, TOP), ==, red);
    clear_to(view, (rc_gfx_color) {1.0f, 0.0f, 0.0f, 1.0f}, RC_GFX_STORE_OP_DISCARD);
    RC_CHECK(pixel(draw_loaded(view, &fix->arena), LEFT, TOP), ==, clear);
}


RC_TEST_STEP(gfx_texture, a_write_of_part_after_a_discard_leaves_zeros, fix)
{
    rc_gfx_texture texture = texture_make(rc_vec2i_make(2, 1), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    rc_gfx_texture_view view = rc_gfx_texture_view_make(texture, NULL);

    clear_to(view, (rc_gfx_color) {0.0f, 1.0f, 0.0f, 1.0f}, RC_GFX_STORE_OP_DISCARD);
    write_texel(texture, 0, 0, red_texel);

    rc_image image = draw_loaded(view, &fix->arena);

    RC_CHECK(pixel(image, LEFT, TOP), ==, red);
    RC_CHECK(pixel(image, RIGHT, TOP), ==, clear);
}


// ---- sRGB ----

RC_TEST_STEP(gfx_texture, an_srgb_texture_decodes_when_read, fix)
{
    // sRGB's 188 is linear 0.5029, 128.2, and alpha is linear already
    static const uint8_t texel[] = {188, 0, 255, 188};
    rc_gfx_texture texture = texture_make(rc_vec2i_make(1, 1), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB, false);

    write_texel(texture, 0, 0, texel);
    check_close(pixel(draw_loaded(rc_gfx_texture_view_make(texture, NULL), &fix->arena), LEFT, TOP),
                rc_vec4f_make(128.0f, 0.0f, 255.0f, 188.0f));
}


RC_TEST_STEP(gfx_texture, views_of_twin_formats_read_the_same_bytes, fix)
{
    static const uint8_t texel[] = {188, 0, 255, 188};
    static const uint8_t formats[] = {RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB};
    rc_vec4f bytes = rc_vec4f_make(188.0f, 0.0f, 255.0f, 188.0f);
    rc_vec4f decoded = rc_vec4f_make(128.0f, 0.0f, 255.0f, 188.0f);

    for (uint32_t i = 0; i < 2; i++) {
        rc_gfx_texture texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
            .size = {.x = 1, .y = 1},
            .format = formats[i],
            .usage = RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | RC_GFX_TEXTURE_USAGE_COPY_DST,
            .view_formats = {formats[1 - i]}
        });
        rc_gfx_texture_view as_bytes = rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {.format = formats[0]});
        rc_gfx_texture_view as_srgb = rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {.format = formats[1]});

        write_texel(texture, 0, 0, texel);
        RC_CHECK(pixel(draw_loaded(as_bytes, &fix->arena), LEFT, TOP), ==, bytes);
        check_close(pixel(draw_loaded(as_srgb, &fix->arena), LEFT, TOP), decoded);

        // Both at once, then a write, which must reach both
        rc_image both = draw_two(as_bytes, as_srgb, plain.scale, plain.bias, &fix->arena);

        RC_CHECK(pixel(both, LEFT, TOP), ==, bytes);
        check_close(pixel(both, RIGHT, TOP), decoded);
        write_texel(texture, 0, 0, red_texel);
        RC_CHECK(pixel(draw_loaded(as_srgb, &fix->arena), LEFT, TOP), ==, red);
        RC_CHECK(pixel(draw_loaded(as_bytes, &fix->arena), LEFT, TOP), ==, red);
    }
}


// ---- every format ----

// A texel of a format, and what it reads as: value through a shader that scales it by scale.
typedef struct format_case {
    uint8_t format;
    uint8_t texel_size;
    uint32_t words[4];  // the texel, as little-endian words
    rc_vec4f scale;
    rc_vec4f value;     // 0 to 255
    rc_gfx_color clear; // the same value to clear to, where the format can be drawn to
    uint8_t read_as;    // the binding that reads it
    bool drawn;
} format_case;

#define ONES {1.0f, 1.0f, 1.0f, 1.0f}
#define EACH(x) {(x), (x), (x), (x)}

// Values are chosen to show as 51, 102, 204 and 153 where a format can hold them, in the order of
// rc_gfx_texture_format. The channels a format lacks read as 0, and alpha as 1.
static const format_case format_cases[] = {
    {RC_GFX_TEXTURE_FORMAT_R8_UNORM, 1, {0x33}, ONES, {51, 0, 0, 255}, {0.2f, 0, 0, 0}, FLOATS, true},
    {RC_GFX_TEXTURE_FORMAT_R8_SNORM, 1, {0x7F}, ONES, {255, 0, 0, 255}, {0}, FLOATS, false},
    {RC_GFX_TEXTURE_FORMAT_R8_UINT, 1, {0x33}, EACH(1 / 255.0f), {51, 0, 0, 1}, {51, 0, 0, 0}, UINTS, true},
    {RC_GFX_TEXTURE_FORMAT_R8_SINT, 1, {0xCD}, EACH(-1 / 255.0f), {51, 0, 0, 0}, {-51, 0, 0, 0}, SINTS, true},
    {RC_GFX_TEXTURE_FORMAT_R16_UINT, 2, {0x3333}, EACH(1 / 65535.0f), {51, 0, 0, 0}, {13107, 0, 0, 0}, UINTS, true},
    {RC_GFX_TEXTURE_FORMAT_R16_SINT, 2, {0xCCCD}, EACH(-1 / 65535.0f), {51, 0, 0, 0}, {-13107, 0, 0, 0}, SINTS, true},
    {RC_GFX_TEXTURE_FORMAT_R16_FLOAT, 2, {0x3266}, ONES, {51, 0, 0, 255}, {0.2f, 0, 0, 0}, FLOATS, true},
    {RC_GFX_TEXTURE_FORMAT_RG8_UNORM, 2, {0x6633}, ONES, {51, 102, 0, 255}, {0.2f, 0.4f, 0, 0}, FLOATS, true},
    {RC_GFX_TEXTURE_FORMAT_RG8_SNORM, 2, {0x817F}, {1, -1, 1, 1}, {255, 255, 0, 255}, {0}, FLOATS, false},
    {RC_GFX_TEXTURE_FORMAT_RG8_UINT, 2, {0x6633}, EACH(1 / 255.0f), {51, 102, 0, 1}, {51, 102, 0, 0}, UINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RG8_SINT, 2, {0x9ACD}, EACH(-1 / 255.0f), {51, 102, 0, 0}, {-51, -102, 0, 0}, SINTS, true},
    {RC_GFX_TEXTURE_FORMAT_R32_UINT, 4, {0x33333333}, EACH(1 / 4294967296.0f), {51, 0, 0, 0}, {858993472.0f, 0, 0, 0}, UINTS, true},
    {RC_GFX_TEXTURE_FORMAT_R32_SINT, 4, {0xCCCCCCCD}, EACH(-1 / 4294967296.0f), {51, 0, 0, 0}, {-858993472.0f, 0, 0, 0}, SINTS, true},
    {RC_GFX_TEXTURE_FORMAT_R32_FLOAT, 4, {0x3E4CCCCD}, ONES, {51, 0, 0, 255}, {0.2f, 0, 0, 0}, FLOATS, true},
    {RC_GFX_TEXTURE_FORMAT_RG16_UINT, 4, {0x66663333}, EACH(1 / 65535.0f), {51, 102, 0, 0}, {13107, 26214, 0, 0}, UINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RG16_SINT, 4, {0x999ACCCD}, EACH(-1 / 65535.0f), {51, 102, 0, 0}, {-13107, -26214, 0, 0}, SINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RG16_FLOAT, 4, {0x36663266}, ONES, {51, 102, 0, 255}, {0.2f, 0.4f, 0, 0}, FLOATS, true},
    {RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, 4, {0x99CC6633}, ONES, {51, 102, 204, 153}, {0.2f, 0.4f, 0.8f, 0.6f}, FLOATS, true},
    {RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB, 4, {0x99FF00BC}, ONES, {128, 0, 255, 153}, {0.503f, 0, 1, 0.6f}, FLOATS, true},
    {RC_GFX_TEXTURE_FORMAT_RGBA8_SNORM, 4, {0x7F81007F}, {1, 1, -1, 1}, {255, 0, 255, 255}, {0}, FLOATS, false},
    {RC_GFX_TEXTURE_FORMAT_RGBA8_UINT, 4, {0x99CC6633}, EACH(1 / 255.0f), {51, 102, 204, 153}, {51, 102, 204, 153}, UINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RGBA8_SINT, 4, {0x9A85B3CD}, EACH(-1 / 255.0f), {51, 77, 123, 102}, {-51, -77, -123, -102}, SINTS, true},
    {RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM, 4, {0x99CC6633}, ONES, {204, 102, 51, 153}, {0.8f, 0.4f, 0.2f, 0.6f}, FLOATS, true},
    {RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB, 4, {0x99FF00BC}, ONES, {255, 0, 128, 153}, {1, 0, 0.503f, 0.6f}, FLOATS, true},

    // Exponent 15, so mantissas of 64, 128 and 256 are 0.125, 0.25 and 0.5
    {RC_GFX_TEXTURE_FORMAT_RGB9E5_UFLOAT, 4, {15u << 27 | 256u << 18 | 128u << 9 | 64u}, EACH(1), {32, 64, 128, 255}, {0}, FLOATS, false},
    {RC_GFX_TEXTURE_FORMAT_RGB10A2_UINT, 4, {2u << 30 | 818u << 20 | 409u << 10 | 205u}, {1 / 1023.0f, 1 / 1023.0f, 1 / 1023.0f, 1 / 3.0f},
     {51, 102, 204, 170}, {205, 409, 818, 2}, UINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RGB10A2_UNORM, 4, {2u << 30 | 818u << 20 | 409u << 10 | 205u}, ONES, {51, 102, 204, 170},
     {0.2f, 0.4f, 0.8f, 0.6667f}, FLOATS, true},

    // 11, 11 and 10 bits, 5 of them exponents: 0.25, 0.5 and 1
    {RC_GFX_TEXTURE_FORMAT_RG11B10_UFLOAT, 4, {15u << 27 | 14u << 17 | 13u << 6}, ONES, {64, 128, 255, 255}, {0}, FLOATS, false},
    {RC_GFX_TEXTURE_FORMAT_RG32_UINT, 8, {0x33333333, 0x66666666}, EACH(1 / 4294967296.0f), {51, 102, 0, 0},
     {858993472.0f, 1717986944.0f, 0, 0}, UINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RG32_SINT, 8, {0xCCCCCCCD, 0x9999999A}, EACH(-1 / 4294967296.0f), {51, 102, 0, 0},
     {-858993472.0f, -1717986944.0f, 0, 0}, SINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RG32_FLOAT, 8, {0x3E4CCCCD, 0x3ECCCCCD}, ONES, {51, 102, 0, 255}, {0.2f, 0.4f, 0, 0}, FLOATS, true},
    {RC_GFX_TEXTURE_FORMAT_RGBA16_UINT, 8, {0x66663333, 0x9999CCCC}, EACH(1 / 65535.0f), {51, 102, 204, 153},
     {13107, 26214, 52428, 39321}, UINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RGBA16_SINT, 8, {0x999ACCCD, 0xCCCD999A}, EACH(-1 / 65535.0f), {51, 102, 102, 51},
     {-13107, -26214, -26214, -13107}, SINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT, 8, {0x36663266, 0x38CD3A66}, ONES, {51, 102, 204, 153}, {0.2f, 0.4f, 0.8f, 0.6f}, FLOATS, true},
    {RC_GFX_TEXTURE_FORMAT_RGBA32_UINT, 16, {0x33333333, 0x66666666, 0xCCCCCCCC, 0x99999999}, EACH(1 / 4294967296.0f),
     {51, 102, 204, 153}, {858993472.0f, 1717986944.0f, 3435973888.0f, 2576980480.0f}, UINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RGBA32_SINT, 16, {0xCCCCCCCD, 0x9999999A, 0x9999999A, 0xCCCCCCCD}, EACH(-1 / 4294967296.0f),
     {51, 102, 102, 51}, {-858993472.0f, -1717986944.0f, -1717986944.0f, -858993472.0f}, SINTS, true},
    {RC_GFX_TEXTURE_FORMAT_RGBA32_FLOAT, 16, {0x3E4CCCCD, 0x3ECCCCCD, 0x3F4CCCCD, 0x3F19999A}, ONES, {51, 102, 204, 153},
     {0.2f, 0.4f, 0.8f, 0.6f}, FLOATS, true}
};

// Every format but the depth ones, which come last, has a case
RC_STATIC_ASSERT(RC_COUNT(format_cases) == RC_GFX_TEXTURE_FORMAT_DEPTH16_UNORM - 1);


// The surface after drawing texture over it, read as c says.
static rc_image draw_case(rc_gfx_texture texture, const format_case *c, rc_arena *arena)
{
    rc_str fragments[] = {[FLOATS] = RC_STR("fs_load"), [UINTS] = RC_STR("fs_load_uint"), [SINTS] = RC_STR("fs_load_sint")};
    reading r = {.fragment = fragments[c->read_as], .binding = c->read_as, .params = {.scale = c->scale, .uv_scale = plain.uv_scale}};

    return draw(rc_gfx_texture_view_make(texture, NULL), &r, arena);
}


RC_TEST_STEP(gfx_texture, every_format_reads_back_what_is_written, fix)
{
    // 3 texels wide, so rows of the smaller ones aren't a multiple of 4 bytes, as GL's default is,
    // and all zeros but the last of the last row
    rc_vec2i size = rc_vec2i_make(3, 2);

    for (uint32_t i = 0; i < RC_COUNT(format_cases); i++) {
        const format_case *c = &format_cases[i];
        uint8_t texels[6 * 16] = {0};
        rc_gfx_texture texture = texture_make(size, c->format, false);

        rc_memcpy(texels + 5 * c->texel_size, c->words, c->texel_size);
        write_all(texture, size, texels, 6u * c->texel_size);

        rc_image image = draw_case(texture, c, &fix->arena);

        check_close(pixel(image, 53, BOTTOM), c->value);
        RC_CHECK(pixel(image, 32, BOTTOM).x, ==, 0.0f);
        RC_CHECK(pixel(image, 53, TOP).x, ==, 0.0f);
        rc_gfx_texture_release(texture);
    }
}


RC_TEST_STEP(gfx_texture, every_drawable_format_reads_back_what_it_is_cleared_to, fix)
{
    for (uint32_t i = 0; i < RC_COUNT(format_cases); i++) {
        const format_case *c = &format_cases[i];

        if (!c->drawn) {
            continue;
        }

        rc_gfx_texture texture = texture_make(rc_vec2i_make(4, 4), c->format, true);

        clear_to(rc_gfx_texture_view_make(texture, NULL), c->clear, RC_GFX_STORE_OP_STORE);
        check_close(pixel(draw_case(texture, c, &fix->arena), LEFT, TOP), c->value);
        rc_gfx_texture_release(texture);
    }
}


RC_TEST_STEP(gfx_texture, integers_are_drawn_as_they_are, fix)
{
    static const format_case cases[] = {
        {RC_GFX_TEXTURE_FORMAT_RGBA8_UINT, 4, {0}, EACH(1 / 255.0f), {51, 102, 204, 153}, {0}, UINTS, true},
        {RC_GFX_TEXTURE_FORMAT_R32_UINT, 4, {0}, EACH(1 / 255.0f), {51, 0, 0, 1}, {0}, UINTS, true},
        {RC_GFX_TEXTURE_FORMAT_RGBA8_SINT, 4, {0}, EACH(-1 / 255.0f), {51, 77, 123, 102}, {0}, SINTS, true}
    };

    for (uint32_t i = 0; i < RC_COUNT(cases); i++) {
        rc_str fragment = cases[i].read_as == UINTS ? RC_STR("fs_uint") : RC_STR("fs_sint");
        rc_gfx_texture texture = texture_make(rc_vec2i_make(4, 4), cases[i].format, true);

        draw_with(pipeline_make(cases[i].format, RC_STR("vs"), fragment), (rc_gfx_bind_group) {0}, (rc_gfx_bind_group) {0}, texture);
        check_close(pixel(draw_case(texture, &cases[i], &fix->arena), LEFT, TOP), cases[i].value);
    }
}


// Whether WebGPU can blend what is drawn to c's format: it can for all that can be drawn to, but
// integers and 32-bit floats.
static bool is_blendable(const format_case *c)
{
    bool float32 = c->format == RC_GFX_TEXTURE_FORMAT_R32_FLOAT || c->format == RC_GFX_TEXTURE_FORMAT_RG32_FLOAT ||
                   c->format == RC_GFX_TEXTURE_FORMAT_RGBA32_FLOAT;

    return c->drawn && c->read_as == FLOATS && !float32;
}


RC_TEST_STEP(gfx_texture, every_blendable_format_blends, fix)
{
    rc_gfx_blend_component add = {.src_factor = RC_GFX_BLEND_FACTOR_CONSTANT, .dst_factor = RC_GFX_BLEND_FACTOR_ONE};

    for (uint32_t i = 0; i < RC_COUNT(format_cases); i++) {
        const format_case *c = &format_cases[i];

        if (!is_blendable(c)) {
            continue;
        }

        // Ones, times the format's value, added to zeros
        rc_gfx_color_target_state target = {.format = c->format, .blend = {.color = add, .alpha = add}};
        rc_gfx_texture texture = texture_make(rc_vec2i_make(4, 4), c->format, true);
        rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
        rc_gfx_render_pass pass = rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
            .color_attachments = {{.view = rc_gfx_texture_view_make(texture, NULL)}}
        });

        rc_gfx_render_pass_set_blend_constant(pass, c->clear);
        rc_gfx_render_pass_set_pipeline(pass, pipeline_for_target(target, RC_STR("vs"), RC_STR("fs_ones")));
        rc_gfx_render_pass_draw(pass, 3, 1, 0, 0);
        rc_gfx_render_pass_end(pass);
        submit(encoder);
        check_close(pixel(draw_case(texture, c, &fix->arena), LEFT, TOP), c->value);
    }
}


RC_TEST_STEP(gfx_texture, integer_clears_are_clamped_to_the_format, fix)
{
    static const format_case cases[] = {
        {RC_GFX_TEXTURE_FORMAT_RGBA8_UINT, 4, {0}, EACH(1 / 255.0f), {255, 0, 255, 10}, {300, -5, 4294967295.0f, 10}, UINTS, true},
        {RC_GFX_TEXTURE_FORMAT_RGB10A2_UINT, 4, {0}, {1 / 1023.0f, 1, 1, 1 / 3.0f}, {255, 0, 255, 255}, {5000, -1, 7, 9}, UINTS, true},
        {RC_GFX_TEXTURE_FORMAT_RGBA8_SINT, 4, {0}, {1 / 127.0f, -1 / 128.0f, 1, 1}, {255, 255, 255, 0},
         {128, -129, 1, -1e20f}, SINTS, true},

        // As a float, 0xFFFFFFFF is 2^32, one more than fits
        {RC_GFX_TEXTURE_FORMAT_RGBA32_UINT, 16, {0}, EACH(1 / 4294967296.0f), {255, 0, 128, 0},
         {4294967295.0f, -1e20f, 2147483648.0f, 0}, UINTS, true},
        {RC_GFX_TEXTURE_FORMAT_RGBA32_SINT, 16, {0}, {1 / 2147483648.0f, -1 / 2147483648.0f, 1, 1}, {255, 255, 0, 0},
         {1e20f, -1e20f, 0, 0}, SINTS, true}
    };

    for (uint32_t i = 0; i < RC_COUNT(cases); i++) {
        rc_gfx_texture texture = texture_make(rc_vec2i_make(4, 4), cases[i].format, true);

        clear_to(rc_gfx_texture_view_make(texture, NULL), cases[i].clear, RC_GFX_STORE_OP_STORE);
        check_close(pixel(draw_case(texture, &cases[i], &fix->arena), LEFT, TOP), cases[i].value);
    }
}


RC_TEST_STEP(gfx_texture, a_texture_read_without_a_sampler_ignores_the_last_one, fix)
{
    static const uint32_t texel = 0x33333333;
    static const format_case uint_case = {.scale = {1 / 4294967296.0f, 0, 0, 0}, .read_as = UINTS};
    rc_gfx_texture texture = texture_make(rc_vec2i_make(1, 1), RC_GFX_TEXTURE_FORMAT_R32_UINT, false);
    rc_gfx_texture_view filtered = rc_gfx_texture_view_make(rgba8_texture(rc_vec2i_make(1, 1), red_texel), NULL);
    reading r = {.fragment = RC_STR("fs_sample"), .binding = FLOATS, .params = plain, .sampler = rc_gfx_sampler_make(&linear)};

    // Integers read as zeros through a sampler that filters, which stays bound if it isn't released
    write_texel(texture, 0, 0, (const uint8_t *)&texel);
    draw(filtered, &r, &fix->arena);
    check_close(pixel(draw_case(texture, &uint_case, &fix->arena), LEFT, TOP), rc_vec4f_make(51.0f, 0.0f, 0.0f, 0.0f));
}


// ---- depth ----

// Clear texture, of a depth format, to depth, along with a colour texture of the same size, 4 by 4.
static void clear_depth(rc_gfx_texture texture, float depth)
{
    rc_gfx_texture colour = texture_make(rc_vec2i_make(4, 4), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();

    rc_gfx_render_pass_end(rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{.view = rc_gfx_texture_view_make(colour, NULL)}},
        .depth_stencil_attachment = {.view = rc_gfx_texture_view_make(texture, NULL), .depth_clear_value = depth}
    }));
    submit(encoder);
}


// The surface after drawing it white where 0.5 passes compare against texture's depth, and black
// where it doesn't.
static rc_image draw_compared(rc_gfx_texture texture, uint8_t compare, rc_arena *arena)
{
    rc_gfx_render_pipeline pipeline = pipeline_make(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, RC_STR("vs"), RC_STR("fs_compare"));
    rc_gfx_sampler sampler = rc_gfx_sampler_make(&(rc_gfx_sampler_desc) {.compare = compare});
    rc_gfx_bind_group textures = rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 0),
        .entries = {{.binding = DEPTHS, .resource = {.texture_view = rc_gfx_texture_view_make(texture, NULL)}}}
    });

    draw_with(pipeline, textures, sampler_group(pipeline, 2, sampler), rc_gfx_surface_current_texture());
    return rc_gfx_read_surface(arena);
}


RC_TEST_STEP(gfx_texture, depth_reads_as_a_value_and_through_comparisons, fix)
{
    static const uint8_t formats[] = {
        RC_GFX_TEXTURE_FORMAT_DEPTH16_UNORM,
        RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS,
        RC_GFX_TEXTURE_FORMAT_DEPTH32_FLOAT
    };
    reading r = {.fragment = RC_STR("fs_load_depth"), .binding = DEPTHS, .params = plain};

    for (uint32_t i = 0; i < RC_COUNT(formats); i++) {
        rc_gfx_texture texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
            .size = {.x = 4, .y = 4},
            .format = formats[i],
            .usage = RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT
        });

        clear_depth(texture, 0.2f);
        check_close(pixel(draw(rc_gfx_texture_view_make(texture, NULL), &r, &fix->arena), LEFT, TOP), rc_vec4f_make(51, 51, 51, 51));
        RC_CHECK(pixel(draw_compared(texture, RC_GFX_COMPARE_FUNCTION_GREATER, &fix->arena), LEFT, TOP), ==, white);
        RC_CHECK(pixel(draw_compared(texture, RC_GFX_COMPARE_FUNCTION_LESS, &fix->arena), LEFT, TOP), ==, black);
    }
}


RC_TEST_STEP(gfx_texture, depth16_can_be_written, fix)
{
    static const uint16_t depths[] = {0x3333, 0xCCCC};
    rc_gfx_texture texture = texture_make(rc_vec2i_make(2, 1), RC_GFX_TEXTURE_FORMAT_DEPTH16_UNORM, false);

    write_all(texture, rc_vec2i_make(2, 1), depths, sizeof(depths));

    rc_image image = draw_compared(texture, RC_GFX_COMPARE_FUNCTION_GREATER, &fix->arena);

    RC_CHECK(pixel(image, LEFT, TOP), ==, white);
    RC_CHECK(pixel(image, RIGHT, TOP), ==, black);
}


// ---- drawing to what is read later ----

RC_TEST_STEP(gfx_texture, what_is_drawn_to_a_texture_reads_the_right_way_up, fix)
{
    rc_gfx_texture source = rgba8_texture(rc_vec2i_make(2, 2), red_green_blue_white);
    rc_gfx_texture target = texture_make(rc_vec2i_make(SIZE, SIZE), RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM, true);
    reading r = {.fragment = RC_STR("fs_load"), .binding = FLOATS, .params = plain};

    draw_to(target, RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM, rc_gfx_texture_view_make(source, NULL), &r);

    rc_image image = draw_loaded(rc_gfx_texture_view_make(target, NULL), &fix->arena);

    RC_CHECK(pixel(image, LEFT, TOP), ==, red);
    RC_CHECK(pixel(image, RIGHT, TOP), ==, green);
    RC_CHECK(pixel(image, LEFT, BOTTOM), ==, blue);
    RC_CHECK(pixel(image, RIGHT, BOTTOM), ==, white);
}


RC_TEST_STEP(gfx_texture, the_surface_can_be_written_and_read, fix)
{
    static const uint8_t blue_bgra[] = {255, 0, 0, 255};
    rc_gfx_texture copy = texture_make(rc_vec2i_make(SIZE, SIZE), RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, true);
    reading r = {.fragment = RC_STR("fs_load"), .binding = FLOATS, .params = plain};

    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM,
        .usage = RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT | RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | RC_GFX_TEXTURE_USAGE_COPY_DST
    });
    write_texel(rc_gfx_surface_current_texture(), 5, 3, blue_bgra);
    draw_to(copy, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), NULL), &r);

    // Read back as the bytes it holds, so blue is first
    rc_image written = rc_gfx_read_surface(&fix->arena);

    RC_CHECK(pixel(written, 5, 3), ==, red);
    RC_CHECK(pixel(written, 4, 3), ==, clear);
    draw_to(rc_gfx_surface_current_texture(), RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM, rc_gfx_texture_view_make(copy, NULL), &r);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 5, 3), ==, red);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 5, SIZE - 4), ==, clear);
}
