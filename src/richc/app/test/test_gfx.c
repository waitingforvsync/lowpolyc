// test_gfx.c
//
// Pixel tests for gfx, on a device with no window (src/gfx/headless.h): what draws land where, as
// WebGPU puts them, and what present shows of them. They check points well inside and outside each
// shape rather than whole images, as renderers differ at edges. Where there is no GL (under node,
// or with no EGL), they skip.
//
// Positions are in WebGPU's clip space, and pixels in its framebuffer, row 0 at the top: x from -1
// to 1 is column 0 to SIZE, and y from 1 to -1 is row 0 to SIZE. Colours are chosen so that what
// is expected lies well clear of a rounding tie (0.2, 0.4 and 0.8 are 51, 102 and 204 exactly).

#include "gfx/headless.h"
#include "gfx/present.h"
#include "richc/gfx/gfx.h"
#include "richc/test.h"
#include "shaders/solid.wgsl.h"

// The window's size, and the surface's
enum {
    SIZE = 64
};

// The triangles of the vertex buffer, as first vertices: three each, x, y and z
enum {
    UPRIGHT = 0,    // counter-clockwise, apex up: (0, 0.5), base from (-0.5, -0.5) to (0.5, -0.5)
    CLOCKWISE = 3,  // the same, wound the other way
    NEAR = 6,       // covering the target, at depth 0.25
    FAR = 9,        // covering the target, at depth 0.75
    BEHIND = 12,    // covering the target, at depth -0.25, so outside WebGPU's 0 to 1
    SMALL = 15      // around the origin, 0.2 across
};

static const float vertices[] = {
    -0.5f, -0.5f, 0.5f,   0.5f, -0.5f, 0.5f,   0.0f, 0.5f, 0.5f,
    -0.5f, -0.5f, 0.5f,   0.0f, 0.5f, 0.5f,    0.5f, -0.5f, 0.5f,
    -1.0f, -1.0f, 0.25f,  3.0f, -1.0f, 0.25f,  -1.0f, 3.0f, 0.25f,
    -1.0f, -1.0f, 0.75f,  3.0f, -1.0f, 0.75f,  -1.0f, 3.0f, 0.75f,
    -1.0f, -1.0f, -0.25f, 3.0f, -1.0f, -0.25f, -1.0f, 3.0f, -0.25f,
    -0.1f, -0.1f, 0.5f,   0.1f, -0.1f, 0.5f,   0.0f, 0.1f, 0.5f
};

// The offsets of instances: none for single draws, then two apart for instanced ones
static const float offsets[] = {0.0f, 0.0f, -0.5f, 0.0f, 0.5f, 0.0f};

// Where the instanced offsets start in their buffer
#define INSTANCED_OFFSETS (2 * sizeof(float))

// The colours, red and blue, at the two offsets uniform bindings may have
#define COLOUR_STRIDE 256u

static const rc_gfx_color colours[] = {{1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};

// Pixels as bytes, as images hold them
static const rc_vec4f black = {0.0f, 0.0f, 0.0f, 255.0f};
static const rc_vec4f red = {255.0f, 0.0f, 0.0f, 255.0f};
static const rc_vec4f blue = {0.0f, 0.0f, 255.0f, 255.0f};

// The pipeline that draws in one colour, its buffers and its bind groups.
typedef struct solid {
    rc_gfx_render_pipeline pipeline;
    rc_gfx_buffer vertices;
    rc_gfx_buffer offsets;
    rc_gfx_buffer colours;
    rc_gfx_bind_group empty;      // group 0, which the shader leaves empty
    rc_gfx_bind_group colour[2];  // group 1, red and blue
} solid;

RC_TEST_GROUP_DATA(gfx) {
    rc_arena arena;
};


RC_TEST_GROUP_INIT(gfx, fix)
{
    if (!rc_gfx_init_headless(rc_vec2i_make(SIZE, SIZE))) {
        rc_test_skip(RC_STR("no GL to draw with here"));
    }

    fix->arena = rc_arena_make_default();
}


RC_TEST_GROUP_DEINIT(gfx, fix)
{
    rc_arena_release(&fix->arena);
    rc_gfx_deinit();
}


// ---- making things ----

// A buffer for usage, holding size bytes from data, written while mapped at creation.
static rc_gfx_buffer buffer_holding(const void *data, uint32_t size, uint32_t usage)
{
    rc_gfx_buffer buffer = rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {.size = size, .usage = usage, .mapped_at_creation = true});

    rc_memcpy(rc_gfx_buffer_mapped_range(buffer).data, data, size);
    rc_gfx_buffer_unmap(buffer);
    return buffer;
}


// A uniform buffer with the colours COLOUR_STRIDE apart, written through the queue.
static rc_gfx_buffer colour_buffer(void)
{
    rc_gfx_buffer buffer = rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {
        .size = COLOUR_STRIDE * 2,
        .usage = RC_GFX_BUFFER_USAGE_UNIFORM | RC_GFX_BUFFER_USAGE_COPY_DST
    });

    for (uint32_t i = 0; i < RC_COUNT(colours); i++) {
        rc_view_bytes colour = {.data = (const uint8_t *)&colours[i], .num = sizeof(colours[i])};

        rc_gfx_queue_write_buffer(buffer, COLOUR_STRIDE * i, colour);
    }

    return buffer;
}


// The bind group of solid's pipeline's group 1 with colour i.
static rc_gfx_bind_group colour_group(const solid *s, uint32_t i)
{
    return rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(s->pipeline, 1),
        .entries = {{.binding = 0, .resource = {.buffer = s->colours, .offset = COLOUR_STRIDE * i, .size = sizeof(colours[i])}}}
    });
}


// The pipeline drawing to target with primitive, and depth if depth's format isn't NONE.
static rc_gfx_render_pipeline solid_pipeline(uint8_t target, rc_gfx_primitive_state primitive, rc_gfx_depth_stencil_state depth)
{
    rc_gfx_shader_module module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &solid_wgsl});
    rc_gfx_render_pipeline pipeline = rc_gfx_render_pipeline_make(&(rc_gfx_render_pipeline_desc) {
        .vertex = {
            .module = module,
            .buffers = {
                {.array_stride = 3 * sizeof(float), .attributes = {{.format = RC_GFX_VERTEX_FORMAT_FLOAT32X3, .shader_location = 0}}},
                {
                    .array_stride = 2 * sizeof(float),
                    .step_mode = RC_GFX_VERTEX_STEP_MODE_INSTANCE,
                    .attributes = {{.format = RC_GFX_VERTEX_FORMAT_FLOAT32X2, .shader_location = 1}}
                }
            }
        },
        .fragment = {.module = module, .targets = {{.format = target}}},
        .primitive = primitive,
        .depth_stencil = depth
    });

    rc_gfx_shader_module_release(module);
    return pipeline;
}


// Everything to draw solid shapes to target with primitive and depth.
static solid solid_make(uint8_t target, rc_gfx_primitive_state primitive, rc_gfx_depth_stencil_state depth)
{
    solid s = {
        .pipeline = solid_pipeline(target, primitive, depth),
        .vertices = buffer_holding(vertices, sizeof(vertices), RC_GFX_BUFFER_USAGE_VERTEX),
        .offsets = buffer_holding(offsets, sizeof(offsets), RC_GFX_BUFFER_USAGE_VERTEX),
        .colours = colour_buffer()
    };

    s.empty = rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {.layout = rc_gfx_render_pipeline_bind_group_layout(s.pipeline, 0)});
    s.colour[0] = colour_group(&s, 0);
    s.colour[1] = colour_group(&s, 1);
    return s;
}


// Set the surface up as format, with no view formats, and the rest WebGPU's defaults.
static void configure(uint8_t format)
{
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {.format = format});
}


// A view of this frame's surface texture as format (0: its own).
static rc_gfx_texture_view surface_view(uint8_t format)
{
    return rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), &(rc_gfx_texture_view_desc) {.format = format});
}


// ---- drawing ----

// Start a pass drawing to view, which it first clears to clear.
static rc_gfx_render_pass begin_clearing(rc_gfx_command_encoder encoder, rc_gfx_texture_view view, rc_gfx_color clear)
{
    return rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{.view = view, .clear_value = clear, .load_op = RC_GFX_LOAD_OP_CLEAR}}
    });
}


// Draw the triangle whose first vertex is first, count times side by side if instanced (or once,
// in place), in colour i.
static void draw(rc_gfx_render_pass pass, const solid *s, uint32_t first, uint32_t i, bool instanced)
{
    rc_gfx_render_pass_set_pipeline(pass, s->pipeline);
    rc_gfx_render_pass_set_bind_group(pass, 0, s->empty);
    rc_gfx_render_pass_set_bind_group(pass, 1, s->colour[i]);
    rc_gfx_render_pass_set_vertex_buffer(pass, 0, s->vertices, 0, 0);
    rc_gfx_render_pass_set_vertex_buffer(pass, 1, s->offsets, instanced ? INSTANCED_OFFSETS : 0, 0);
    rc_gfx_render_pass_draw(pass, 3, instanced ? 2 : 1, first, 0);
}


// Finish encoder and submit what it recorded.
static void submit(rc_gfx_command_encoder encoder)
{
    rc_gfx_queue_submit(rc_gfx_command_encoder_finish(encoder));
}


// Clear this frame's surface texture, through a view of view_format (0: its own), to clear.
static void clear_surface(uint8_t view_format, rc_gfx_color clear)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();

    rc_gfx_render_pass_end(begin_clearing(encoder, surface_view(view_format), clear));
    submit(encoder);
}


// Draw the triangle whose first vertex is first in red, once, over black, on this frame's surface
// texture, through a view of view_format (0: its own), which s's pipeline must draw to.
static void draw_red_triangle(const solid *s, uint32_t first, uint8_t view_format)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin_clearing(encoder, surface_view(view_format), (rc_gfx_color) {0.0f, 0.0f, 0.0f, 1.0f});

    draw(pass, s, first, 0, false);
    rc_gfx_render_pass_end(pass);
    submit(encoder);
}


// Run a pass over this frame's surface texture, through a view of view_format (0: its own), that
// loads what it holds and draws nothing, then does store_op.
static void load_surface(uint8_t view_format, uint8_t store_op)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();

    rc_gfx_render_pass_end(rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{.view = surface_view(view_format), .load_op = RC_GFX_LOAD_OP_LOAD, .store_op = store_op}}
    }));
    submit(encoder);
}


// ---- reading ----

// The pixel at (x, y) of image, as its bytes.
static rc_vec4f pixel(rc_image image, int32_t x, int32_t y)
{
    uint32_t colour = rc_image_get(image, rc_vec2i_make(x, y));

    return rc_vec4f_make((float)(colour & 255u), (float)(colour >> 8 & 255u), (float)(colour >> 16 & 255u), (float)(colour >> 24));
}


// actual, with each component within one of expected's taken as equal to it, so a check against
// expected allows renderers' rounding and shows actual when that isn't all.
static rc_vec4f within_one(rc_vec4f actual, rc_vec4f expected)
{
    float a[4] = {actual.x, actual.y, actual.z, actual.w};
    float e[4] = {expected.x, expected.y, expected.z, expected.w};

    for (uint32_t i = 0; i < 4; i++) {
        a[i] = rc_abs_f32(a[i] - e[i]) <= 1.0f ? e[i] : a[i];
    }

    return rc_vec4f_make(a[0], a[1], a[2], a[3]);
}


// Check that image shows the upright triangle in red over black, the right way up: wide near its
// base, narrow near its apex. Upside down, the two would swap.
static void check_upright(rc_image image)
{
    RC_CHECK(pixel(image, 20, 44), ==, red);
    RC_CHECK(pixel(image, 20, 20), ==, black);
}


// What the window shows at its centre, after presenting the frame.
static rc_vec4f presented_centre(rc_arena *arena)
{
    RC_CHECK_TRUE(rc_gfx_present());
    return pixel(rc_gfx_read_window(arena), SIZE / 2, SIZE / 2);
}


// ---- where things are drawn ----

RC_TEST_STEP(gfx, a_clear_fills_the_surface, fix)
{
    configure(rc_gfx_surface_preferred_format());
    clear_surface(0, (rc_gfx_color) {0.2f, 0.4f, 0.8f, 1.0f});

    rc_image image = rc_gfx_read_surface(&fix->arena);

    RC_CHECK(pixel(image, 0, 0), ==, rc_vec4f_make(51.0f, 102.0f, 204.0f, 255.0f));
    RC_CHECK(pixel(image, SIZE - 1, SIZE - 1), ==, rc_vec4f_make(51.0f, 102.0f, 204.0f, 255.0f));
}


RC_TEST_STEP(gfx, a_triangle_is_upright_with_row_0_at_the_top, fix)
{
    configure(rc_gfx_surface_preferred_format());

    solid s = solid_make(rc_gfx_surface_preferred_format(), (rc_gfx_primitive_state) {0}, (rc_gfx_depth_stencil_state) {0});

    draw_red_triangle(&s, UPRIGHT, 0);

    rc_image image = rc_gfx_read_surface(&fix->arena);

    // Near the base, wide; near the apex, narrow; above the apex, nothing. Drawn upside down, the
    // first two would swap.
    RC_CHECK(pixel(image, 20, 44), ==, red);
    RC_CHECK(pixel(image, 20, 20), ==, black);
    RC_CHECK(pixel(image, 32, 20), ==, red);
    RC_CHECK(pixel(image, 32, 8), ==, black);
}


RC_TEST_STEP(gfx, culling_keeps_counter_clockwise_triangles, fix)
{
    configure(rc_gfx_surface_preferred_format());

    solid s = solid_make(rc_gfx_surface_preferred_format(), (rc_gfx_primitive_state) {.cull_mode = RC_GFX_CULL_MODE_BACK},
                         (rc_gfx_depth_stencil_state) {0});

    draw_red_triangle(&s, UPRIGHT, 0);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 32, 40), ==, red);
    RC_CHECK_TRUE(rc_gfx_present());

    draw_red_triangle(&s, CLOCKWISE, 0);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 32, 40), ==, black);
}


RC_TEST_STEP(gfx, a_clockwise_front_face_culls_the_other_way, fix)
{
    configure(rc_gfx_surface_preferred_format());

    rc_gfx_primitive_state primitive = {.front_face = RC_GFX_FRONT_FACE_CW, .cull_mode = RC_GFX_CULL_MODE_BACK};
    solid s = solid_make(rc_gfx_surface_preferred_format(), primitive, (rc_gfx_depth_stencil_state) {0});

    draw_red_triangle(&s, CLOCKWISE, 0);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 32, 40), ==, red);
    RC_CHECK_TRUE(rc_gfx_present());

    draw_red_triangle(&s, UPRIGHT, 0);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 32, 40), ==, black);
}


RC_TEST_STEP(gfx, instances_step_through_their_buffer, fix)
{
    configure(rc_gfx_surface_preferred_format());

    solid s = solid_make(rc_gfx_surface_preferred_format(), (rc_gfx_primitive_state) {0}, (rc_gfx_depth_stencil_state) {0});
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin_clearing(encoder, surface_view(0), (rc_gfx_color) {0.0f, 0.0f, 0.0f, 1.0f});

    draw(pass, &s, SMALL, 1, true);
    rc_gfx_render_pass_end(pass);
    submit(encoder);

    rc_image image = rc_gfx_read_surface(&fix->arena);

    // At x -0.5 and 0.5, and not between them
    RC_CHECK(pixel(image, 16, 32), ==, blue);
    RC_CHECK(pixel(image, 48, 32), ==, blue);
    RC_CHECK(pixel(image, 32, 32), ==, black);
}


// Draw first's triangle in red, then second's in blue, over a depth texture cleared to 1, with
// the depth test LESS and no culling, returning the surface's centre.
static rc_vec4f draw_in_depth(uint32_t first, uint32_t second, rc_arena *arena)
{
    rc_gfx_depth_stencil_state depth = {
        .format = RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS,
        .depth_write_enabled = true,
        .depth_compare = RC_GFX_COMPARE_FUNCTION_LESS
    };
    solid s = solid_make(rc_gfx_surface_preferred_format(), (rc_gfx_primitive_state) {0}, depth);
    rc_gfx_texture depth_texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = {SIZE, SIZE, 1},
        .format = RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS,
        .usage = RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT
    });
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{.view = surface_view(0), .clear_value = {0.0f, 0.0f, 0.0f, 1.0f}}},
        .depth_stencil_attachment = {.view = rc_gfx_texture_view_make(depth_texture, NULL), .depth_clear_value = 1.0f}
    });

    draw(pass, &s, first, 0, false);
    draw(pass, &s, second, 1, false);
    rc_gfx_render_pass_end(pass);
    submit(encoder);
    return pixel(rc_gfx_read_surface(arena), SIZE / 2, SIZE / 2);
}


RC_TEST_STEP(gfx, the_nearer_shape_is_drawn_whichever_comes_first, fix)
{
    configure(rc_gfx_surface_preferred_format());
    RC_CHECK(draw_in_depth(NEAR, FAR, &fix->arena), ==, red);
    RC_CHECK_TRUE(rc_gfx_present());
    RC_CHECK(draw_in_depth(FAR, NEAR, &fix->arena), ==, blue);
}


RC_TEST_STEP(gfx, depth_outside_0_to_1_is_clipped, fix)
{
    configure(rc_gfx_surface_preferred_format());

    solid s = solid_make(rc_gfx_surface_preferred_format(), (rc_gfx_primitive_state) {0}, (rc_gfx_depth_stencil_state) {0});

    // GL's clip space runs from -1, but WebGPU's from 0
    draw_red_triangle(&s, BEHIND, 0);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), SIZE / 2, SIZE / 2), ==, black);
}


// ---- what passes keep ----

RC_TEST_STEP(gfx, loading_keeps_and_discarding_leaves_zeros, fix)
{
    configure(rc_gfx_surface_preferred_format());
    clear_surface(0, (rc_gfx_color) {1.0f, 0.0f, 0.0f, 1.0f});

    // A pass that loads and stores keeps what was there
    load_surface(0, RC_GFX_STORE_OP_STORE);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), ==, red);

    // One that discards at its end leaves what reads as zeros, and so does a pass that loads that
    load_surface(0, RC_GFX_STORE_OP_DISCARD);
    load_surface(0, RC_GFX_STORE_OP_STORE);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), ==, rc_vec4f_make_zero());
}


RC_TEST_STEP(gfx, loading_a_new_frame_reads_zeros, fix)
{
    configure(rc_gfx_surface_preferred_format());

    // The surface keeps its GL texture from frame to frame, so it still holds this frame's red
    clear_surface(0, (rc_gfx_color) {1.0f, 0.0f, 0.0f, 1.0f});
    RC_CHECK_TRUE(rc_gfx_present());

    // The next frame's texture is new, as WebGPU's canvas's is: loaded, it holds zeros. (Only where
    // GL keeps what an invalidated texture held can this fail: Mesa does, NVIDIA's driver doesn't.)
    load_surface(0, RC_GFX_STORE_OP_STORE);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), SIZE / 2, SIZE / 2), ==, rc_vec4f_make_zero());
}


// ---- formats and views ----

RC_TEST_STEP(gfx, an_srgb_view_encodes_what_it_draws, fix)
{
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .view_formats = {RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB}
    });

    // Linear 0.1, 0.8 and 0.15 are sRGB's 89.0, 231.1 and 108.0
    clear_surface(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB, (rc_gfx_color) {0.1f, 0.8f, 0.15f, 1.0f});
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), ==, rc_vec4f_make(89.0f, 231.0f, 108.0f, 255.0f));
    RC_CHECK(presented_centre(&fix->arena), ==, rc_vec4f_make(89.0f, 231.0f, 108.0f, 255.0f));
}


RC_TEST_STEP(gfx, the_plain_view_loads_what_the_srgb_view_drew, fix)
{
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .view_formats = {RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB}
    });
    clear_surface(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB, (rc_gfx_color) {0.1f, 0.8f, 0.15f, 0.4f});

    // The bytes move from one GL texture to the other unchanged
    load_surface(0, RC_GFX_STORE_OP_STORE);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), ==, rc_vec4f_make(89.0f, 231.0f, 108.0f, 102.0f));
}


RC_TEST_STEP(gfx, views_of_either_format_load_what_the_other_drew, fix)
{
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .view_formats = {RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB}
    });

    solid srgb = solid_make(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB, (rc_gfx_primitive_state) {0}, (rc_gfx_depth_stencil_state) {0});
    solid plain = solid_make(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, (rc_gfx_primitive_state) {0}, (rc_gfx_depth_stencil_state) {0});

    // Drawn through the sRGB view, loaded through the plain one: a copy that encodes
    draw_red_triangle(&srgb, UPRIGHT, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB);
    load_surface(0, RC_GFX_STORE_OP_STORE);
    check_upright(rc_gfx_read_surface(&fix->arena));
    RC_CHECK_TRUE(rc_gfx_present());

    // Drawn through the plain view, loaded through the sRGB one: a copy that decodes, and the sRGB
    // GL texture's bytes are read as they are
    draw_red_triangle(&plain, UPRIGHT, 0);
    load_surface(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB, RC_GFX_STORE_OP_STORE);
    check_upright(rc_gfx_read_surface(&fix->arena));
    clear_surface(0, (rc_gfx_color) {0.2f, 0.4f, 0.8f, 0.4f});
    load_surface(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB, RC_GFX_STORE_OP_STORE);
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), ==, rc_vec4f_make(51.0f, 102.0f, 204.0f, 102.0f));
}


RC_TEST_STEP(gfx, bgra_bytes_are_blue_first, fix)
{
    configure(RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM);
    clear_surface(0, (rc_gfx_color) {0.2f, 0.4f, 0.8f, 1.0f});

    // GL holds BGRA as RGBA, so the bytes read back are swapped to WebGPU's order; the colour
    // shown is the one cleared to
    RC_CHECK(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), ==, rc_vec4f_make(204.0f, 102.0f, 51.0f, 255.0f));
    RC_CHECK(presented_centre(&fix->arena), ==, rc_vec4f_make(51.0f, 102.0f, 204.0f, 255.0f));
}


// ---- what present shows ----

RC_TEST_STEP(gfx, present_shows_row_0_at_the_top, fix)
{
    configure(rc_gfx_surface_preferred_format());

    solid s = solid_make(rc_gfx_surface_preferred_format(), (rc_gfx_primitive_state) {0}, (rc_gfx_depth_stencil_state) {0});

    draw_red_triangle(&s, UPRIGHT, 0);
    RC_CHECK_TRUE(rc_gfx_present());
    check_upright(rc_gfx_read_window(&fix->arena));
}


RC_TEST_STEP(gfx, a_converting_present_shows_row_0_at_the_top, fix)
{
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = rc_gfx_surface_preferred_format(),
        .color_space = RC_GFX_COLOR_SPACE_SRGB_LINEAR
    });

    // Linear red and black are sRGB's
    solid s = solid_make(rc_gfx_surface_preferred_format(), (rc_gfx_primitive_state) {0}, (rc_gfx_depth_stencil_state) {0});

    draw_red_triangle(&s, UPRIGHT, 0);
    RC_CHECK_TRUE(rc_gfx_present());
    check_upright(rc_gfx_read_window(&fix->arena));
}


RC_TEST_STEP(gfx, an_opaque_surface_shows_alpha_as_1, fix)
{
    configure(rc_gfx_surface_preferred_format());
    clear_surface(0, (rc_gfx_color) {0.2f, 0.4f, 0.8f, 0.4f});
    RC_CHECK(presented_centre(&fix->arena), ==, rc_vec4f_make(51.0f, 102.0f, 204.0f, 255.0f));
}


RC_TEST_STEP(gfx, a_premultiplied_surface_keeps_alpha, fix)
{
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = rc_gfx_surface_preferred_format(),
        .alpha_mode = RC_GFX_ALPHA_MODE_PREMULTIPLIED
    });
    clear_surface(0, (rc_gfx_color) {0.2f, 0.2f, 0.2f, 0.4f});
    RC_CHECK(presented_centre(&fix->arena), ==, rc_vec4f_make(51.0f, 51.0f, 51.0f, 102.0f));
}


RC_TEST_STEP(gfx, an_undrawn_surface_shows_transparent_black, fix)
{
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = rc_gfx_surface_preferred_format(),
        .alpha_mode = RC_GFX_ALPHA_MODE_PREMULTIPLIED
    });
    (void)rc_gfx_surface_current_texture();
    RC_CHECK(presented_centre(&fix->arena), ==, rc_vec4f_make_zero());

    // Opaque, it is black
    configure(rc_gfx_surface_preferred_format());
    (void)rc_gfx_surface_current_texture();
    RC_CHECK(presented_centre(&fix->arena), ==, black);
}


// Clear a surface in color_space to clear, and return what present shows of it.
static rc_vec4f shown_in(uint8_t color_space, rc_gfx_color clear, rc_arena *arena)
{
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {.format = rc_gfx_surface_preferred_format(), .color_space = color_space});
    clear_surface(0, clear);
    return presented_centre(arena);
}


RC_TEST_STEP(gfx, srgb_linear_values_are_encoded, fix)
{
    // The cleared byte 204, linear 0.8, is sRGB's 231.1
    RC_CHECK(shown_in(RC_GFX_COLOR_SPACE_SRGB_LINEAR, (rc_gfx_color) {0.8f, 0.8f, 0.8f, 1.0f}, &fix->arena), ==,
             rc_vec4f_make(231.0f, 231.0f, 231.0f, 255.0f));
}


RC_TEST_STEP(gfx, premultiplied_colours_are_converted_unmultiplied, fix)
{
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = rc_gfx_surface_preferred_format(),
        .color_space = RC_GFX_COLOR_SPACE_SRGB_LINEAR,
        .alpha_mode = RC_GFX_ALPHA_MODE_PREMULTIPLIED
    });

    // Green and blue, 0.2 at alpha 0.4, are linear 0.5, sRGB's 0.735, times 0.4 is 75.0. Red, 0.6,
    // is 1.5, out of gamut, clamped to 1, which times 0.4 is 102.
    clear_surface(0, (rc_gfx_color) {0.6f, 0.2f, 0.2f, 0.4f});
    RC_CHECK(presented_centre(&fix->arena), ==, rc_vec4f_make(102.0f, 75.0f, 75.0f, 102.0f));
}


RC_TEST_STEP(gfx, display_p3_values_are_converted_to_srgb, fix)
{
    // The cleared bytes 51, 102, 204, worked out apart: 26.5, 103.5, 211.1 and 109.7, 171.2, 236.6
    rc_gfx_color clear = {0.2f, 0.4f, 0.8f, 1.0f};
    rc_vec4f p3 = shown_in(RC_GFX_COLOR_SPACE_DISPLAY_P3, clear, &fix->arena);
    rc_vec4f p3_linear = shown_in(RC_GFX_COLOR_SPACE_DISPLAY_P3_LINEAR, clear, &fix->arena);

    RC_CHECK(within_one(p3, rc_vec4f_make(27.0f, 104.0f, 211.0f, 255.0f)), ==, rc_vec4f_make(27.0f, 104.0f, 211.0f, 255.0f));
    RC_CHECK(within_one(p3_linear, rc_vec4f_make(110.0f, 171.0f, 237.0f, 255.0f)), ==, rc_vec4f_make(110.0f, 171.0f, 237.0f, 255.0f));
}


RC_TEST_STEP(gfx, a_float_surface_is_clamped_to_the_window, fix)
{
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT,
        .tone_mapping = {.mode = RC_GFX_TONE_MAPPING_MODE_EXTENDED}
    });
    clear_surface(0, (rc_gfx_color) {2.0f, 0.4f, -1.0f, 1.0f});
    RC_CHECK(presented_centre(&fix->arena), ==, rc_vec4f_make(255.0f, 102.0f, 0.0f, 255.0f));
}
