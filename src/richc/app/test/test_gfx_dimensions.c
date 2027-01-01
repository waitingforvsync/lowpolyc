// test_gfx_dimensions.c
//
// Pixel tests for gfx's textures with mips, layers, faces and slices, on a device with no window
// (src/gfx/headless.h): what is written or drawn to one mip of one layer is what shaders read
// there, and nowhere else. They skip where there is no GL.
//
// Most read one place in a texture, by drawing its colour over the whole surface. Texels are
// coloured by where they are, so one read from the wrong place shows.

#include "gfx_test.h"

#include "gfx/headless.h"
#include "richc/gfx/gfx.h"
#include "richc/test.h"
#include "shaders/dimensions.wgsl.h"

// The bindings the shader reads textures of each kind from
enum {
    FLAT = 1,
    ARRAY = 2,
    CUBE = 3,
    VOLUME = 4,
    UINT_ARRAY = 5,
    SINT_VOLUME = 6,
    DEPTH_ARRAY = 7,
    DEPTH_CUBE = 8,
    OTHER = 9
};

enum {
    EVERY_USAGE = RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | RC_GFX_TEXTURE_USAGE_COPY_DST | RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT
};

// The shader's Params, and the padding that ends them.
typedef struct params {
    rc_vec4f at;
    rc_vec4f scale;
    float level;
    float padding[3];
} params;

// A cube's face: the direction to its middle, and the ways its texture's u and v run.
typedef struct cube_face {
    rc_vec3f middle;
    rc_vec3f u;
    rc_vec3f v;
} cube_face;

// The faces in order, +x, -x, +y, -y, +z and -z, as WebGPU lays them out
static const cube_face faces[6] = {
    {{1, 0, 0}, {0, 0, -1}, {0, -1, 0}},
    {{-1, 0, 0}, {0, 0, 1}, {0, -1, 0}},
    {{0, 1, 0}, {1, 0, 0}, {0, 0, 1}},
    {{0, -1, 0}, {1, 0, 0}, {0, 0, -1}},
    {{0, 0, 1}, {1, 0, 0}, {0, -1, 0}},
    {{0, 0, -1}, {-1, 0, 0}, {0, -1, 0}}
};

static const rc_gfx_sampler_desc linear = {.mag_filter = RC_GFX_FILTER_MODE_LINEAR, .min_filter = RC_GFX_FILTER_MODE_LINEAR};

static const rc_gfx_color opaque_red = {1.0f, 0.0f, 0.0f, 1.0f};
static const rc_gfx_color opaque_blue = {0.0f, 0.0f, 1.0f, 1.0f};

RC_TEST_GROUP_DATA(gfx_dimensions) {
    rc_arena arena;
};


RC_TEST_GROUP_INIT(gfx_dimensions, fix)
{
    if (!rc_gfx_init_headless(rc_vec2i_make(SIZE, SIZE))) {
        rc_test_skip(RC_STR("no GL to draw with here"));
    }

    fix->arena = rc_arena_make_default();
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {.format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM});
}


RC_TEST_GROUP_DEINIT(gfx_dimensions, fix)
{
    rc_arena_release(&fix->arena);
    rc_gfx_deinit();
}


// ---- texels ----

// The colour of the texel at (x, y) of a mip and layer, as bytes: different for each, for mips and
// layers under 8, and repeating every 4 texels across and down.
static rc_vec4f colour_at(uint32_t level, uint32_t layer, int32_t x, int32_t y)
{
    return rc_vec4f_make(
        30.0f * (float)level + 10.0f,
        30.0f * (float)layer + 10.0f,
        60.0f * (float)(x % 4) + 15.0f * (float)(y % 4) + 5.0f,
        255.0f
    );
}


// Write every texel of texture's mip level, of size, as colour_at says, in one write, which has
// gaps between both its rows and its layers.
static void write_mip(rc_gfx_texture texture, uint32_t level, rc_vec3i size, rc_arena scratch)
{
    uint32_t stride = 4 * (uint32_t)size.x + 8;
    uint32_t rows = (uint32_t)size.y + 1;
    uint32_t bytes = stride * rows * (uint32_t)size.z;
    uint8_t *data = rc_arena_alloc_zero(&scratch, bytes);

    for (int32_t i = 0; i < size.x * size.y * size.z; i++) {
        int32_t x = i % size.x;
        int32_t y = i / size.x % size.y;
        uint32_t layer = (uint32_t)(i / (size.x * size.y));
        rc_vec4f colour = colour_at(level, layer, x, y);
        uint8_t *texel = data + (layer * rows + (uint32_t)y) * stride + 4 * (uint32_t)x;

        texel[0] = (uint8_t)colour.x;
        texel[1] = (uint8_t)colour.y;
        texel[2] = (uint8_t)colour.z;
        texel[3] = (uint8_t)colour.w;
    }

    rc_gfx_queue_write_texture(
        (rc_gfx_texel_copy_texture_info) {.texture = texture, .mip_level = level},
        (rc_view_bytes) {.data = data, .num = bytes},
        (rc_gfx_texel_copy_buffer_layout) {.bytes_per_row = stride, .rows_per_image = rows},
        size
    );
}


// Write one texel, of bytes bytes, to a mip of texture at origin.
static void write_texel(rc_gfx_texture texture, uint32_t level, rc_vec3i origin, const void *texel, uint32_t bytes)
{
    rc_gfx_queue_write_texture(
        (rc_gfx_texel_copy_texture_info) {.texture = texture, .mip_level = level, .origin = origin},
        (rc_view_bytes) {.data = texel, .num = bytes},
        (rc_gfx_texel_copy_buffer_layout) {0},
        rc_vec3i_make(1, 1, 1)
    );
}


// ---- drawing ----

// What to read: with the shader's fragment entry point, the texture at binding, at a place, and
// through a sampler for its group 1, if it takes one. Values are scaled, or if scale is zeros, not.
typedef struct reading {
    rc_str fragment;
    uint32_t binding;
    rc_vec4f at;
    float level;
    rc_vec4f scale;
    rc_gfx_sampler sampler;
} reading;

// The pipeline drawing to format with the shader's entry point called fragment.
static rc_gfx_render_pipeline pipeline_make(uint8_t format, rc_str fragment)
{
    rc_gfx_shader_module module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &dimensions_wgsl});
    rc_gfx_render_pipeline pipeline = rc_gfx_render_pipeline_make(&(rc_gfx_render_pipeline_desc) {
        .vertex = {.module = module},
        .fragment = {.module = module, .entry_point = fragment, .targets = {{.format = format}}}
    });

    rc_gfx_shader_module_release(module);
    return pipeline;
}


// A uniform buffer with the Params of r.
static rc_gfx_buffer params_buffer(const reading *r)
{
    rc_vec4f ones = rc_vec4f_make(1.0f, 1.0f, 1.0f, 1.0f);
    params p = {.at = r->at, .scale = r->scale.x == 0.0f ? ones : r->scale, .level = r->level};
    rc_gfx_buffer buffer = rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {
        .size = sizeof(p),
        .usage = RC_GFX_BUFFER_USAGE_UNIFORM | RC_GFX_BUFFER_USAGE_COPY_DST
    });

    rc_gfx_queue_write_buffer(buffer, 0, (rc_view_bytes) {.data = (const uint8_t *)&p, .num = sizeof(p)});
    return buffer;
}


// Record a pass drawing view over all of target, of format, as r says.
static void record_draw(rc_gfx_command_encoder encoder, rc_gfx_color_attachment target, rc_gfx_texture_view view, const reading *r)
{
    bool compares = r->binding == DEPTH_ARRAY || r->binding == DEPTH_CUBE;
    rc_gfx_render_pipeline pipeline = pipeline_make(target.view.format, r->fragment);
    rc_gfx_bind_group textures = rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 0),
        .entries = {
            {.binding = 0, .resource = {.buffer = params_buffer(r)}},
            {.binding = r->binding, .resource = {.texture_view = view}}
        }
    });
    rc_gfx_render_pass pass = rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {target}
    });

    rc_gfx_render_pass_set_pipeline(pass, pipeline);
    rc_gfx_render_pass_set_bind_group(pass, 0, textures);
    if (!rc_gfx_sampler_is_none(r->sampler)) {
        rc_gfx_render_pass_set_bind_group(pass, 1, rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
            .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 1),
            .entries = {{.binding = compares ? 1 : 0, .resource = {.sampler = r->sampler}}}
        }));
    }

    rc_gfx_render_pass_draw(pass, 3, 1, 0, 0);
    rc_gfx_render_pass_end(pass);
}


// The colour view has where r says, as bytes.
static rc_vec4f read(rc_gfx_texture_view view, const reading *r, rc_arena scratch)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_color_attachment surface = {.view = rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), NULL)};

    record_draw(encoder, surface, view, r);
    submit(encoder);
    return pixel(rc_gfx_read_surface(&scratch), SIZE / 2, SIZE / 2);
}


// The colour of the texel (x, y) in a layer of a mip of view, of an array.
static rc_vec4f read_array(rc_gfx_texture_view view, uint32_t level, uint32_t layer, int32_t x, int32_t y, rc_arena scratch)
{
    return read(view, &(reading) {
        .fragment = RC_STR("fs_array_load"),
        .binding = ARRAY,
        .at = {(float)x, (float)y, (float)layer, 0.0f},
        .level = (float)level
    }, scratch);
}


// The colour of the texel (x, y) in a slice of a mip of view, of a 3D texture.
static rc_vec4f read_volume(rc_gfx_texture_view view, uint32_t level, uint32_t slice, int32_t x, int32_t y, rc_arena scratch)
{
    return read(view, &(reading) {
        .fragment = RC_STR("fs_volume_load"),
        .binding = VOLUME,
        .at = {(float)x, (float)y, (float)slice, 0.0f},
        .level = (float)level
    }, scratch);
}


// The colour of the texel (x, y) in a mip of view, of a 2D texture.
static rc_vec4f read_flat(rc_gfx_texture_view view, uint32_t level, int32_t x, int32_t y, rc_arena scratch)
{
    return read(view, &(reading) {
        .fragment = RC_STR("fs_flat_load"),
        .binding = FLAT,
        .at = {(float)x, (float)y, 0.0f, 0.0f},
        .level = (float)level
    }, scratch);
}


// The direction to the middle of the texel (x, y) of a cube's face, 2 texels wide.
static rc_vec4f direction_to(uint32_t face, int32_t x, int32_t y)
{
    rc_vec3f u = rc_vec3f_scalar_mul(faces[face].u, (float)x - 0.5f);
    rc_vec3f v = rc_vec3f_scalar_mul(faces[face].v, (float)y - 0.5f);
    rc_vec3f direction = rc_vec3f_add(faces[face].middle, rc_vec3f_add(u, v));

    return rc_vec4f_make(direction.x, direction.y, direction.z, 0.0f);
}


// The colour of the texel (x, y) in a face of a mip, 2 texels wide, of view, of a cube.
static rc_vec4f read_cube(rc_gfx_texture_view view, uint32_t level, uint32_t face, int32_t x, int32_t y, rc_arena scratch)
{
    rc_gfx_sampler sampler = rc_gfx_sampler_make(NULL);
    rc_vec4f colour = read(view, &(reading) {
        .fragment = RC_STR("fs_cube"),
        .binding = CUBE,
        .at = direction_to(face, x, y),
        .level = (float)level,
        .sampler = sampler
    }, scratch);

    rc_gfx_sampler_release(sampler);
    return colour;
}


// ---- views ----

// The view of one mip of texture, with all its layers.
static rc_gfx_texture_view view_of_mip(rc_gfx_texture texture, uint32_t level)
{
    return rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {.base_mip_level = level, .mip_level_count = 1});
}


// The view of one mip and one layer of texture, a 2D one, to draw to.
static rc_gfx_texture_view view_of_layer(rc_gfx_texture texture, uint32_t level, uint32_t layer)
{
    return rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {
        .dimension = RC_GFX_TEXTURE_VIEW_DIMENSION_2D,
        .base_mip_level = level,
        .mip_level_count = 1,
        .base_array_layer = layer
    });
}


// The view of all of a cube texture.
static rc_gfx_texture_view view_of_cube(rc_gfx_texture texture)
{
    return rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {.dimension = RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE});
}


// Do a pass with no draws on attachment.
static void touch(rc_gfx_color_attachment attachment)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();

    rc_gfx_render_pass_end(rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {attachment}
    }));
    submit(encoder);
}


// An RGBA8_UNORM texture for every use, of size and with mips mips.
static rc_gfx_texture texture_make(uint8_t dimension, uint8_t binding_dimension, rc_vec3i size, uint32_t mips)
{
    return rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = size,
        .dimension = dimension,
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .usage = EVERY_USAGE,
        .mip_level_count = mips,
        .view_formats = {RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB},
        .texture_binding_view_dimension = binding_dimension
    });
}


static rc_gfx_texture flat_make(int32_t width, int32_t height, uint32_t mips)
{
    return texture_make(RC_GFX_TEXTURE_DIMENSION_2D, RC_GFX_TEXTURE_VIEW_DIMENSION_NONE, rc_vec3i_make(width, height, 1), mips);
}


static rc_gfx_texture array_make(int32_t width, int32_t height, int32_t layers, uint32_t mips)
{
    return texture_make(RC_GFX_TEXTURE_DIMENSION_2D, RC_GFX_TEXTURE_VIEW_DIMENSION_NONE, rc_vec3i_make(width, height, layers), mips);
}


static rc_gfx_texture cube_make(int32_t width, uint32_t mips)
{
    return texture_make(RC_GFX_TEXTURE_DIMENSION_2D, RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE, rc_vec3i_make(width, width, 6), mips);
}


static rc_gfx_texture volume_make(rc_vec3i size, uint32_t mips)
{
    return texture_make(RC_GFX_TEXTURE_DIMENSION_3D, RC_GFX_TEXTURE_VIEW_DIMENSION_NONE, size, mips);
}


// ---- mips ----

RC_TEST_STEP(gfx_dimensions, each_mip_is_written_and_read_apart, fix)
{
    // 4 by 2, 2 by 1, and 1 by 1, as no side goes below 1
    static const rc_vec3i sizes[] = {{4, 2, 1}, {2, 1, 1}, {1, 1, 1}};
    rc_gfx_texture texture = flat_make(4, 2, 3);
    rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);

    for (uint32_t level = 0; level < 3; level++) {
        write_mip(texture, level, sizes[level], fix->arena);
    }

    for (uint32_t level = 0; level < 3; level++) {
        int32_t x = sizes[level].x - 1;
        int32_t y = sizes[level].y - 1;
        rc_vec4f expected = colour_at(level, 0, x, y);

        // As a mip of the whole texture, and as the first of a view of just it
        RC_CHECK(read_flat(whole, level, x, y, fix->arena), ==, expected);
        RC_CHECK(read_flat(view_of_mip(texture, level), 0, x, y, fix->arena), ==, expected);
    }
}


RC_TEST_STEP(gfx_dimensions, mips_are_undefined_apart, fix)
{
    rc_gfx_texture texture = flat_make(4, 4, 3);
    rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);

    touch((rc_gfx_color_attachment) {.view = view_of_layer(texture, 1, 0), .clear_value = opaque_red});
    RC_CHECK(read_flat(whole, 0, 0, 0, fix->arena), ==, clear);
    RC_CHECK(read_flat(whole, 1, 0, 0, fix->arena), ==, red);
    RC_CHECK(read_flat(whole, 2, 0, 0, fix->arena), ==, clear);

    // And discarded apart
    touch((rc_gfx_color_attachment) {.view = view_of_layer(texture, 0, 0), .clear_value = opaque_blue});
    touch((rc_gfx_color_attachment) {.view = view_of_layer(texture, 1, 0), .store_op = RC_GFX_STORE_OP_DISCARD});
    RC_CHECK(read_flat(whole, 0, 0, 0, fix->arena), ==, blue);
    RC_CHECK(read_flat(whole, 1, 0, 0, fix->arena), ==, clear);
}


// The opaque grey whose colours are all byte.
static rc_vec4f grey(float byte)
{
    return rc_vec4f_make(byte, byte, byte, 255.0f);
}


// A 2D texture of width, whose mips, mips of them, are grey, 40 times their number.
static rc_gfx_texture grey_mips_make(int32_t width, uint32_t mips)
{
    rc_gfx_texture texture = flat_make(width, width, mips);

    for (uint32_t i = 0; i < mips; i++) {
        float value = 40.0f * (float)i / 255.0f;

        touch((rc_gfx_color_attachment) {.view = view_of_layer(texture, i, 0), .clear_value = {value, value, value, 1.0f}});
    }

    return texture;
}


// The colour of view, of a 2D texture, sampled as desc says by fragment: fs_flat, in mip level, or
// fs_shown, in the mip the GPU picks.
static rc_vec4f sample_flat(rc_gfx_texture_view view, rc_str fragment, float level, const rc_gfx_sampler_desc *desc, rc_arena scratch)
{
    rc_gfx_sampler sampler = rc_gfx_sampler_make(desc);
    rc_vec4f colour = read(view, &(reading) {
        .fragment = fragment,
        .binding = FLAT,
        .at = {0.5f, 0.5f, 0.0f, 0.0f},
        .level = level,
        .sampler = sampler
    }, scratch);

    rc_gfx_sampler_release(sampler);
    return colour;
}


RC_TEST_STEP(gfx_dimensions, a_mipmap_filter_picks_or_blends_mips, fix)
{
    static const rc_gfx_sampler_desc blended = {.mipmap_filter = RC_GFX_MIPMAP_FILTER_MODE_LINEAR};
    rc_gfx_texture_view view = rc_gfx_texture_view_make(grey_mips_make(16, 5), NULL);
    rc_str fragment = RC_STR("fs_flat");

    RC_CHECK(sample_flat(view, fragment, 1.25f, NULL, fix->arena), ==, grey(40.0f));
    RC_CHECK(sample_flat(view, fragment, 1.75f, NULL, fix->arena), ==, grey(80.0f));
    check_close(sample_flat(view, fragment, 1.25f, &blended, fix->arena), grey(50.0f));
    check_close(sample_flat(view, fragment, 1.75f, &blended, fix->arena), grey(70.0f));
}


RC_TEST_STEP(gfx_dimensions, a_minified_texture_shows_the_mip_its_size_needs, fix)
{
    // The surface is a quarter as wide as the first mip, so shows the third
    rc_gfx_texture texture = grey_mips_make(4 * SIZE, 6);
    rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);
    rc_gfx_texture_view from_1 = rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {.base_mip_level = 1});
    rc_gfx_texture_view from_3 = rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {.base_mip_level = 3});
    rc_gfx_texture_view first_2 = rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {.mip_level_count = 2});
    rc_str shown = RC_STR("fs_shown");

    RC_CHECK(sample_flat(whole, shown, 0.0f, NULL, fix->arena), ==, grey(80.0f));
    RC_CHECK(sample_flat(from_1, shown, 0.0f, NULL, fix->arena), ==, grey(80.0f));
    RC_CHECK(sample_flat(from_3, shown, 0.0f, NULL, fix->arena), ==, grey(120.0f));
    RC_CHECK(sample_flat(first_2, shown, 0.0f, NULL, fix->arena), ==, grey(40.0f));
}


RC_TEST_STEP(gfx_dimensions, lod_clamps_limit_the_mips_used, fix)
{
    static const rc_gfx_sampler_desc at_least_3 = {.lod_min_clamp = 3.0f};
    static const rc_gfx_sampler_desc at_most_1 = {.lod_max_clamp = 1.0f};
    rc_gfx_texture texture = grey_mips_make(4 * SIZE, 6);
    rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);
    rc_gfx_texture_view from_1 = rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {.base_mip_level = 1});
    rc_str shown = RC_STR("fs_shown");

    RC_CHECK(sample_flat(whole, shown, 0.0f, &at_least_3, fix->arena), ==, grey(120.0f));
    RC_CHECK(sample_flat(whole, shown, 0.0f, &at_most_1, fix->arena), ==, grey(40.0f));

    // Counted from the view's first
    RC_CHECK(sample_flat(from_1, shown, 0.0f, &at_least_3, fix->arena), ==, grey(160.0f));
    RC_CHECK(sample_flat(whole, RC_STR("fs_flat"), 5.0f, &at_most_1, fix->arena), ==, grey(40.0f));
}


// Make texture's other mips, mips in all, each by drawing the one before through a linear filter,
// in one command buffer.
static void make_mips(rc_gfx_texture texture, uint32_t mips)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    reading r = {
        .fragment = RC_STR("fs_shown"),
        .binding = FLAT,
        .sampler = rc_gfx_sampler_make(&linear)
    };

    for (uint32_t i = 1; i < mips; i++) {
        record_draw(encoder, (rc_gfx_color_attachment) {.view = view_of_layer(texture, i, 0)}, view_of_mip(texture, i - 1), &r);
    }

    submit(encoder);
}


RC_TEST_STEP(gfx_dimensions, mips_are_made_by_drawing_each_from_the_last, fix)
{
    static const uint8_t formats[] = {RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB};
    static const uint8_t quarters[4][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}};
    const rc_vec4f colours[4] = {red, green, blue, white};

    for (uint32_t f = 0; f < RC_COUNT(formats); f++) {
        rc_gfx_texture texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
            .size = {4, 4, 1},
            .format = formats[f],
            .usage = EVERY_USAGE,
            .mip_level_count = 3
        });
        rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);

        for (int32_t i = 0; i < 16; i++) {
            write_texel(texture, 0, rc_vec3i_make(i % 4, i / 4, 0), quarters[i / 8 * 2 + i % 4 / 2], 4);
        }

        make_mips(texture, 3);
        for (int32_t i = 0; i < 4; i++) {
            RC_CHECK(read_flat(whole, 1, i % 2, i / 2, fix->arena), ==, colours[i]);
        }

        // Each colour is in half the quarters, which are averaged as linear values either way
        check_close(read_flat(whole, 2, 0, 0, fix->arena), rc_vec4f_make(127.5f, 127.5f, 127.5f, 255.0f));
    }
}


RC_TEST_STEP(gfx_dimensions, a_draw_reads_textures_from_different_mips, fix)
{
    rc_gfx_texture first = flat_make(4, 4, 3);
    rc_gfx_texture second = flat_make(4, 4, 3);
    rc_gfx_render_pipeline pipeline = pipeline_make(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, RC_STR("fs_flat_and_other"));
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();

    touch((rc_gfx_color_attachment) {.view = view_of_layer(first, 1, 0), .clear_value = opaque_red});
    touch((rc_gfx_color_attachment) {.view = view_of_layer(second, 2, 0), .clear_value = opaque_blue});

    rc_gfx_render_pass pass = rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{.view = rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), NULL)}}
    });

    rc_gfx_render_pass_set_pipeline(pass, pipeline);
    rc_gfx_render_pass_set_bind_group(pass, 0, rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 0),
        .entries = {
            {.binding = FLAT, .resource = {.texture_view = view_of_mip(first, 1)}},
            {.binding = OTHER, .resource = {.texture_view = view_of_mip(second, 2)}}
        }
    }));
    rc_gfx_render_pass_draw(pass, 3, 1, 0, 0);
    rc_gfx_render_pass_end(pass);
    submit(encoder);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), ==, rc_vec4f_make(255.0f, 0.0f, 255.0f, 255.0f));
}


// ---- arrays ----

RC_TEST_STEP(gfx_dimensions, an_array_is_written_and_read_by_layer, fix)
{
    rc_gfx_texture texture = array_make(4, 2, 3, 2);
    rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);

    // Mips halve in width and height, but keep their layers
    write_mip(texture, 0, rc_vec3i_make(4, 2, 3), fix->arena);
    write_mip(texture, 1, rc_vec3i_make(2, 1, 3), fix->arena);
    for (uint32_t layer = 0; layer < 3; layer++) {
        RC_CHECK(read_array(whole, 0, layer, 3, 1, fix->arena), ==, colour_at(0, layer, 3, 1));
        RC_CHECK(read_array(whole, 0, layer, 1, 0, fix->arena), ==, colour_at(0, layer, 1, 0));
        RC_CHECK(read_array(whole, 1, layer, 1, 0, fix->arena), ==, colour_at(1, layer, 1, 0));
        RC_CHECK(read_array(view_of_mip(texture, 1), 0, layer, 1, 0, fix->arena), ==, colour_at(1, layer, 1, 0));
    }

    reading size = {.fragment = RC_STR("fs_array_size"), .binding = ARRAY, .level = 1.0f};

    RC_CHECK(read(whole, &size, fix->arena), ==, rc_vec4f_make(2.0f, 1.0f, 3.0f, 255.0f));
}


// A new array of 4 layers of 256x256, made once one full of colours has gone, in case the driver
// uses its memory again, so that layers aren't zeros by luck. That one is written, as a driver may
// only note that a texture is cleared.
static rc_gfx_texture reused_array_make(rc_arena scratch)
{
    rc_gfx_texture old = array_make(256, 256, 4, 1);

    write_mip(old, 0, rc_vec3i_make(256, 256, 4), scratch);
    RC_CHECK(read_array(rc_gfx_texture_view_make(old, NULL), 0, 3, 128, 128, scratch), !=, clear);
    rc_gfx_texture_release(old);
    return array_make(256, 256, 4, 1);
}


RC_TEST_STEP(gfx_dimensions, every_layer_of_a_new_array_is_zeros, fix)
{
    rc_gfx_texture_view view = rc_gfx_texture_view_make(reused_array_make(fix->arena), NULL);

    for (uint32_t layer = 0; layer < 4; layer++) {
        RC_CHECK(read_array(view, 0, layer, 128, 128, fix->arena), ==, clear);
    }
}


RC_TEST_STEP(gfx_dimensions, writing_a_whole_layer_first_leaves_the_others_zeros, fix)
{
    rc_gfx_texture texture = reused_array_make(fix->arena);
    rc_gfx_texture_view view = rc_gfx_texture_view_make(texture, NULL);

    write_mip(texture, 0, rc_vec3i_make(256, 256, 1), fix->arena);
    RC_CHECK(read_array(view, 0, 0, 128, 128, fix->arena), ==, colour_at(0, 0, 128, 128));
    for (uint32_t layer = 1; layer < 4; layer++) {
        RC_CHECK(read_array(view, 0, layer, 128, 128, fix->arena), ==, clear);
    }
}


RC_TEST_STEP(gfx_dimensions, a_write_to_some_layers_keeps_the_rest, fix)
{
    static const uint8_t texels[] = {255, 0, 0, 255, 0, 0, 255, 255};
    rc_gfx_texture texture = array_make(1, 1, 4, 1);
    rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);

    // Layers 1 and 2, then 3, each layer one row
    rc_gfx_queue_write_texture(
        (rc_gfx_texel_copy_texture_info) {.texture = texture, .origin = {.z = 1}},
        (rc_view_bytes) {.data = texels, .num = sizeof(texels)},
        (rc_gfx_texel_copy_buffer_layout) {.bytes_per_row = 4, .rows_per_image = 1},
        rc_vec3i_make(1, 1, 2)
    );
    write_texel(texture, 0, rc_vec3i_make(0, 0, 3), texels, 4);
    RC_CHECK(read_array(whole, 0, 0, 0, 0, fix->arena), ==, clear);
    RC_CHECK(read_array(whole, 0, 1, 0, 0, fix->arena), ==, red);
    RC_CHECK(read_array(whole, 0, 2, 0, 0, fix->arena), ==, blue);
    RC_CHECK(read_array(whole, 0, 3, 0, 0, fix->arena), ==, red);
}


RC_TEST_STEP(gfx_dimensions, loading_a_mip_keeps_it_while_the_first_is_undefined, fix)
{
    rc_gfx_texture texture = flat_make(4, 4, 2);

    touch((rc_gfx_color_attachment) {.view = view_of_mip(texture, 1), .clear_value = opaque_red});
    touch((rc_gfx_color_attachment) {.view = view_of_mip(texture, 1), .load_op = RC_GFX_LOAD_OP_LOAD});
    RC_CHECK(read_flat(rc_gfx_texture_view_make(texture, NULL), 1, 0, 0, fix->arena), ==, red);
}


RC_TEST_STEP(gfx_dimensions, drawing_to_a_layer_leaves_the_others, fix)
{
    rc_gfx_texture texture = array_make(4, 4, 3, 2);
    rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);

    touch((rc_gfx_color_attachment) {.view = view_of_layer(texture, 1, 1), .clear_value = opaque_red});
    RC_CHECK(read_array(whole, 1, 0, 0, 0, fix->arena), ==, clear);
    RC_CHECK(read_array(whole, 1, 1, 0, 0, fix->arena), ==, red);
    RC_CHECK(read_array(whole, 1, 2, 0, 0, fix->arena), ==, clear);
    RC_CHECK(read_array(whole, 0, 1, 0, 0, fix->arena), ==, clear);

    // Loading one keeps it, and discarding one zeros just it
    touch((rc_gfx_color_attachment) {.view = view_of_layer(texture, 1, 2), .clear_value = opaque_blue});
    touch((rc_gfx_color_attachment) {.view = view_of_layer(texture, 1, 2), .load_op = RC_GFX_LOAD_OP_LOAD});
    touch((rc_gfx_color_attachment) {
        .view = view_of_layer(texture, 1, 1),
        .load_op = RC_GFX_LOAD_OP_LOAD,
        .store_op = RC_GFX_STORE_OP_DISCARD
    });
    RC_CHECK(read_array(whole, 1, 1, 0, 0, fix->arena), ==, clear);
    RC_CHECK(read_array(whole, 1, 2, 0, 0, fix->arena), ==, blue);
}


RC_TEST_STEP(gfx_dimensions, an_array_layers_mip_is_drawn_from_its_last, fix)
{
    rc_gfx_texture texture = array_make(2, 2, 3, 2);
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();

    write_mip(texture, 0, rc_vec3i_make(2, 2, 3), fix->arena);
    for (uint32_t layer = 0; layer < 3; layer++) {
        rc_gfx_color_attachment target = {.view = view_of_layer(texture, 1, layer)};
        reading r = {.fragment = RC_STR("fs_array_load"), .binding = ARRAY, .at = {1.0f, 1.0f, (float)layer, 0.0f}};

        record_draw(encoder, target, view_of_mip(texture, 0), &r);
    }

    submit(encoder);
    for (uint32_t layer = 0; layer < 3; layer++) {
        RC_CHECK(read_array(rc_gfx_texture_view_make(texture, NULL), 1, layer, 0, 0, fix->arena), ==, colour_at(0, layer, 1, 1));
    }
}


RC_TEST_STEP(gfx_dimensions, an_array_of_one_layer_is_still_an_array, fix)
{
    static const uint8_t texel[] = {255, 0, 0, 255};
    static const rc_gfx_texture_view_desc as_array = {.dimension = RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY};
    rc_vec3i size = rc_vec3i_make(1, 1, 1);
    rc_gfx_texture texture = texture_make(RC_GFX_TEXTURE_DIMENSION_2D, RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY, size, 1);

    write_texel(texture, 0, rc_vec3i_make(0, 0, 0), texel, 4);
    RC_CHECK(read_array(rc_gfx_texture_view_make(texture, &as_array), 0, 0, 0, 0, fix->arena), ==, red);
}


// ---- cubes ----

RC_TEST_STEP(gfx_dimensions, a_cubes_faces_are_where_webgpu_has_them, fix)
{
    rc_gfx_texture texture = cube_make(4, 2);
    rc_gfx_texture_view view = view_of_cube(texture);

    // Its second mip, so that the mips are seen to be apart
    write_mip(texture, 0, rc_vec3i_make(4, 4, 6), fix->arena);
    write_mip(texture, 1, rc_vec3i_make(2, 2, 6), fix->arena);
    for (uint32_t face = 0; face < 6; face++) {
        for (int32_t i = 0; i < 4; i++) {
            RC_CHECK(read_cube(view, 1, face, i % 2, i / 2, fix->arena), ==, colour_at(1, face, i % 2, i / 2));
        }
    }
}


RC_TEST_STEP(gfx_dimensions, a_cubes_faces_are_drawn_to_the_same_way_up, fix)
{
    rc_gfx_texture texture = cube_make(2, 1);
    rc_gfx_sampler nearest = rc_gfx_sampler_make(NULL);

    for (uint32_t face = 0; face < 6; face++) {
        rc_gfx_texture source = flat_make(2, 2, 1);
        rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
        reading shown = {.fragment = RC_STR("fs_shown"), .binding = FLAT, .sampler = nearest};

        write_mip(source, 0, rc_vec3i_make(2, 2, 1), fix->arena);
        record_draw(encoder, (rc_gfx_color_attachment) {.view = view_of_layer(texture, 0, face)}, view_of_mip(source, 0), &shown);
        submit(encoder);
        for (int32_t i = 0; i < 4; i++) {
            RC_CHECK(read_cube(view_of_cube(texture), 0, face, i % 2, i / 2, fix->arena), ==, colour_at(0, 0, i % 2, i / 2));
        }

        // The last is still zeros until it is drawn
        RC_CHECK(read_cube(view_of_cube(texture), 0, 5, 0, 0, fix->arena), ==, face == 5 ? colour_at(0, 0, 0, 0) : clear);
    }
}


// ---- 3D textures ----

RC_TEST_STEP(gfx_dimensions, a_3d_texture_is_written_and_read_by_slice, fix)
{
    rc_gfx_texture texture = volume_make(rc_vec3i_make(2, 4, 4), 3);
    rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);

    // Mips halve in depth too
    write_mip(texture, 0, rc_vec3i_make(2, 4, 4), fix->arena);
    write_mip(texture, 1, rc_vec3i_make(1, 2, 2), fix->arena);
    write_mip(texture, 2, rc_vec3i_make(1, 1, 1), fix->arena);
    for (uint32_t slice = 0; slice < 4; slice++) {
        RC_CHECK(read_volume(whole, 0, slice, 1, 3, fix->arena), ==, colour_at(0, slice, 1, 3));
    }

    RC_CHECK(read_volume(whole, 1, 1, 0, 1, fix->arena), ==, colour_at(1, 1, 0, 1));
    RC_CHECK(read_volume(view_of_mip(texture, 2), 0, 0, 0, 0, fix->arena), ==, colour_at(2, 0, 0, 0));

    reading size = {.fragment = RC_STR("fs_volume_size"), .binding = VOLUME, .level = 1.0f};

    RC_CHECK(read(whole, &size, fix->arena), ==, rc_vec4f_make(1.0f, 2.0f, 2.0f, 255.0f));
}


// The colour of view, of a 3D texture, at depth w, sampled as desc says.
static rc_vec4f sample_volume(rc_gfx_texture_view view, float w, const rc_gfx_sampler_desc *desc, rc_arena scratch)
{
    return read(view, &(reading) {
        .fragment = RC_STR("fs_volume"),
        .binding = VOLUME,
        .at = {0.5f, 0.5f, w, 0.0f},
        .sampler = rc_gfx_sampler_make(desc)
    }, scratch);
}


RC_TEST_STEP(gfx_dimensions, a_3d_texture_is_filtered_and_wraps_between_slices, fix)
{
    static const rc_gfx_sampler_desc repeating = {.address_mode_w = RC_GFX_ADDRESS_MODE_REPEAT};
    static const uint8_t texels[] = {255, 0, 0, 255, 0, 0, 255, 255};
    rc_gfx_texture texture = volume_make(rc_vec3i_make(1, 1, 2), 1);
    rc_gfx_texture_view view = rc_gfx_texture_view_make(texture, NULL);

    write_texel(texture, 0, rc_vec3i_make(0, 0, 0), texels, 4);
    write_texel(texture, 0, rc_vec3i_make(0, 0, 1), texels + 4, 4);
    check_close(sample_volume(view, 0.5f, &linear, fix->arena), rc_vec4f_make(127.5f, 0.0f, 127.5f, 255.0f));
    RC_CHECK(sample_volume(view, 1.25f, NULL, fix->arena), ==, blue);
    RC_CHECK(sample_volume(view, 1.25f, &repeating, fix->arena), ==, red);
}


RC_TEST_STEP(gfx_dimensions, drawing_to_a_slice_leaves_the_others, fix)
{
    rc_gfx_texture texture = volume_make(rc_vec3i_make(4, 4, 6), 2);
    rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);

    touch((rc_gfx_color_attachment) {.view = view_of_mip(texture, 1), .depth_slice = 2, .clear_value = opaque_red});
    touch((rc_gfx_color_attachment) {.view = view_of_mip(texture, 1), .depth_slice = 1, .clear_value = opaque_blue});
    RC_CHECK(read_volume(whole, 1, 0, 0, 0, fix->arena), ==, clear);
    RC_CHECK(read_volume(whole, 1, 1, 0, 0, fix->arena), ==, blue);
    RC_CHECK(read_volume(whole, 1, 2, 0, 0, fix->arena), ==, red);
    RC_CHECK(read_volume(whole, 0, 2, 0, 0, fix->arena), ==, clear);
}


// ---- other kinds of texel ----

RC_TEST_STEP(gfx_dimensions, integers_are_read_from_arrays_and_3d_textures, fix)
{
    static const uint16_t unsigned_texel[] = {51, 102, 204, 153};
    static const int8_t signed_texel[] = {-51, -77, -123, -102};
    rc_gfx_texture array = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = {2, 2, 3},
        .format = RC_GFX_TEXTURE_FORMAT_RGBA16_UINT,
        .usage = EVERY_USAGE,
        .mip_level_count = 2
    });
    rc_gfx_texture volume = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = {2, 2, 4},
        .dimension = RC_GFX_TEXTURE_DIMENSION_3D,
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_SINT,
        .usage = EVERY_USAGE,
        .mip_level_count = 2
    });
    float s = 1.0f / 255.0f;
    reading from_array = {
        .fragment = RC_STR("fs_uint_array_load"), .binding = UINT_ARRAY, .at = {0, 0, 2, 0}, .level = 1, .scale = {s, s, s, s}
    };
    reading from_volume = {
        .fragment = RC_STR("fs_sint_volume_load"), .binding = SINT_VOLUME, .at = {0, 0, 1, 0}, .level = 1, .scale = {-s, -s, -s, -s}
    };

    write_texel(array, 1, rc_vec3i_make(0, 0, 2), unsigned_texel, sizeof(unsigned_texel));
    write_texel(volume, 1, rc_vec3i_make(0, 0, 1), signed_texel, sizeof(signed_texel));
    check_close(read(rc_gfx_texture_view_make(array, NULL), &from_array, fix->arena), rc_vec4f_make(51.0f, 102.0f, 204.0f, 153.0f));
    check_close(read(rc_gfx_texture_view_make(volume, NULL), &from_volume, fix->arena), rc_vec4f_make(51.0f, 77.0f, 123.0f, 102.0f));
}


// A DEPTH32_FLOAT texture 8 texels wide, of layers layers and 2 mips, whose second mip has had each
// layer cleared to 0.2 if its number is even, or else 0.8.
static rc_gfx_texture depths_make(int32_t layers, uint8_t binding_dimension)
{
    rc_gfx_texture colour = flat_make(4, 4, 1);
    rc_gfx_texture texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = {8, 8, layers},
        .format = RC_GFX_TEXTURE_FORMAT_DEPTH32_FLOAT,
        .usage = RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT,
        .mip_level_count = 2,
        .texture_binding_view_dimension = binding_dimension
    });
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();

    for (uint32_t i = 0; i < (uint32_t)layers; i++) {
        rc_gfx_render_pass_end(rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
            .color_attachments = {{.view = rc_gfx_texture_view_make(colour, NULL)}},
            .depth_stencil_attachment = {.view = view_of_layer(texture, 1, i), .depth_clear_value = i % 2 == 0 ? 0.2f : 0.8f}
        }));
    }

    submit(encoder);
    return texture;
}


RC_TEST_STEP(gfx_dimensions, depth_is_drawn_to_and_compared_in_layers_and_faces, fix)
{
    rc_gfx_sampler greater = rc_gfx_sampler_make(&(rc_gfx_sampler_desc) {.compare = RC_GFX_COMPARE_FUNCTION_GREATER});
    rc_gfx_texture_view array = view_of_mip(depths_make(3, RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY), 1);
    rc_gfx_texture_view cube = rc_gfx_texture_view_make(depths_make(6, RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE), &(rc_gfx_texture_view_desc) {
        .dimension = RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE,
        .base_mip_level = 1
    });

    // 0.5 is greater than 0.2, but not 0.8
    for (uint32_t i = 0; i < 3; i++) {
        reading r = {.fragment = RC_STR("fs_depth_array"), .binding = DEPTH_ARRAY, .at = {0.5f, 0.5f, (float)i, 0.0f}, .sampler = greater};

        RC_CHECK(read(array, &r, fix->arena), ==, i % 2 == 0 ? white : black);
    }

    for (uint32_t i = 0; i < 6; i++) {
        reading r = {.fragment = RC_STR("fs_depth_cube"), .binding = DEPTH_CUBE, .at = direction_to(i, 0, 0), .sampler = greater};

        RC_CHECK(read(cube, &r, fix->arena), ==, i % 2 == 0 ? white : black);
    }
}


RC_TEST_STEP(gfx_dimensions, a_discarded_depth_layer_is_zeros_alone, fix)
{
    rc_gfx_texture texture = depths_make(4, RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY);
    rc_gfx_sampler greater = rc_gfx_sampler_make(&(rc_gfx_sampler_desc) {.compare = RC_GFX_COMPARE_FUNCTION_GREATER});
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();

    rc_gfx_render_pass_end(rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{.view = rc_gfx_texture_view_make(flat_make(4, 4, 1), NULL)}},
        .depth_stencil_attachment = {
            .view = view_of_layer(texture, 1, 1),
            .depth_load_op = RC_GFX_LOAD_OP_LOAD,
            .depth_store_op = RC_GFX_STORE_OP_DISCARD
        }
    }));
    submit(encoder);

    // Layer 1 was 0.8, as layer 3 still is
    reading r = {.fragment = RC_STR("fs_depth_array"), .binding = DEPTH_ARRAY, .at = {0.5f, 0.5f, 1.0f, 0.0f}, .sampler = greater};

    RC_CHECK(read(view_of_mip(texture, 1), &r, fix->arena), ==, white);
    r.at.z = 3.0f;
    RC_CHECK(read(view_of_mip(texture, 1), &r, fix->arena), ==, black);
}


// ---- sRGB twins ----

// colour's bytes, decoded from sRGB, as an sRGB view reads them.
static rc_vec4f decoded(rc_vec4f colour)
{
    float c[3] = {colour.x / 255.0f, colour.y / 255.0f, colour.z / 255.0f};

    for (uint32_t i = 0; i < 3; i++) {
        c[i] = 255.0f * (c[i] <= 0.04045f ? c[i] / 12.92f : rc_pow_f32((c[i] + 0.055f) / 1.055f, 2.4f));
    }

    return rc_vec4f_make(c[0], c[1], c[2], colour.w);
}


// The sRGB view of texture as dimension, an rc_gfx_texture_view_dimension, or its own for NONE.
static rc_gfx_texture_view srgb_view(rc_gfx_texture texture, uint8_t dimension)
{
    return rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB,
        .dimension = dimension
    });
}


RC_TEST_STEP(gfx_dimensions, every_mip_and_layer_reads_through_a_twin, fix)
{
    rc_gfx_texture flat = flat_make(4, 2, 2);
    rc_gfx_texture array = array_make(4, 2, 3, 2);
    rc_gfx_texture cube = cube_make(4, 2);
    rc_gfx_texture volume = volume_make(rc_vec3i_make(4, 2, 4), 2);

    write_mip(flat, 0, rc_vec3i_make(4, 2, 1), fix->arena);
    write_mip(flat, 1, rc_vec3i_make(2, 1, 1), fix->arena);
    write_mip(array, 0, rc_vec3i_make(4, 2, 3), fix->arena);
    write_mip(array, 1, rc_vec3i_make(2, 1, 3), fix->arena);
    write_mip(cube, 0, rc_vec3i_make(4, 4, 6), fix->arena);
    write_mip(cube, 1, rc_vec3i_make(2, 2, 6), fix->arena);
    write_mip(volume, 0, rc_vec3i_make(4, 2, 4), fix->arena);
    write_mip(volume, 1, rc_vec3i_make(2, 1, 2), fix->arena);

    check_close(read_flat(srgb_view(flat, 0), 0, 3, 1, fix->arena), decoded(colour_at(0, 0, 3, 1)));
    check_close(read_flat(srgb_view(flat, 0), 1, 1, 0, fix->arena), decoded(colour_at(1, 0, 1, 0)));
    for (uint32_t layer = 0; layer < 3; layer++) {
        check_close(read_array(srgb_view(array, 0), 0, layer, 3, 1, fix->arena), decoded(colour_at(0, layer, 3, 1)));
        check_close(read_array(srgb_view(array, 0), 1, layer, 1, 0, fix->arena), decoded(colour_at(1, layer, 1, 0)));
    }

    for (uint32_t face = 0; face < 6; face++) {
        rc_gfx_texture_view view = srgb_view(cube, RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE);

        check_close(read_cube(view, 1, face, 1, 0, fix->arena), decoded(colour_at(1, face, 1, 0)));
    }

    check_close(read_volume(srgb_view(volume, 0), 0, 3, 3, 1, fix->arena), decoded(colour_at(0, 3, 3, 1)));
    check_close(read_volume(srgb_view(volume, 0), 1, 1, 1, 0, fix->arena), decoded(colour_at(1, 1, 1, 0)));
}


RC_TEST_STEP(gfx_dimensions, drawing_a_layer_through_a_twin_keeps_the_others_bytes, fix)
{
    rc_gfx_texture texture = array_make(2, 2, 3, 2);
    rc_gfx_texture_view whole = rc_gfx_texture_view_make(texture, NULL);

    write_mip(texture, 0, rc_vec3i_make(2, 2, 3), fix->arena);
    write_mip(texture, 1, rc_vec3i_make(1, 1, 3), fix->arena);

    // The mip drawn to goes to the sRGB texture, whole, and back to be read
    touch((rc_gfx_color_attachment) {
        .view = rc_gfx_texture_view_make(texture, &(rc_gfx_texture_view_desc) {
            .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB,
            .dimension = RC_GFX_TEXTURE_VIEW_DIMENSION_2D,
            .mip_level_count = 1,
            .base_array_layer = 1
        }),
        .clear_value = opaque_blue
    });
    RC_CHECK(read_array(whole, 0, 0, 1, 1, fix->arena), ==, colour_at(0, 0, 1, 1));
    RC_CHECK(read_array(whole, 0, 1, 1, 1, fix->arena), ==, blue);
    RC_CHECK(read_array(whole, 0, 2, 1, 0, fix->arena), ==, colour_at(0, 2, 1, 0));
    RC_CHECK(read_array(whole, 1, 1, 0, 0, fix->arena), ==, colour_at(1, 1, 0, 0));
}


// ---- limits ----

RC_TEST_STEP(gfx_dimensions, the_biggest_textures_work, fix)
{
    static const uint8_t texel[] = {255, 0, 0, 255};
    rc_gfx_texture longest = flat_make(4096, 1, 13);
    rc_gfx_texture most_layers = array_make(1, 1, 256, 1);
    rc_gfx_texture deepest = volume_make(rc_vec3i_make(1, 1, 2048), 12);

    write_texel(longest, 12, rc_vec3i_make(0, 0, 0), texel, 4);
    write_texel(most_layers, 0, rc_vec3i_make(0, 0, 255), texel, 4);
    write_texel(deepest, 0, rc_vec3i_make(0, 0, 2047), texel, 4);
    write_texel(deepest, 11, rc_vec3i_make(0, 0, 0), texel, 4);
    RC_CHECK(read_flat(rc_gfx_texture_view_make(longest, NULL), 12, 0, 0, fix->arena), ==, red);
    RC_CHECK(read_array(rc_gfx_texture_view_make(most_layers, NULL), 0, 255, 0, 0, fix->arena), ==, red);
    RC_CHECK(read_volume(rc_gfx_texture_view_make(deepest, NULL), 0, 2047, 0, 0, fix->arena), ==, red);
    RC_CHECK(read_volume(rc_gfx_texture_view_make(deepest, NULL), 11, 0, 0, 0, fix->arena), ==, red);
}
