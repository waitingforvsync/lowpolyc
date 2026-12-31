// textured_cube.c
//
// WebGPU's texturedCube sample (https://webgpu.github.io/webgpu-samples/?sample=texturedCube) in
// C: rotating_cube with a texture, tinted by the cube's positions. It follows the sample's main.ts,
// with rotating_cube's two changes, and a third: the image is made here, a chequerboard that
// darkens from top to bottom, until richc can load PNGs to read the sample's. See
// ../LICENSE.webgpu-samples.txt for the sample's licence.

#include "meshes/cube.h"

#include "richc/app/app.h"
#include "richc/gfx/gfx.h"
#include "richc/image/image.h"
#include "richc/math/mat44f.h"
#include "richc/math/quatf.h"

#include "shaders/basic.vert.wgsl.h"
#include "shaders/sampleTextureMixColor.frag.wgsl.h"

enum {
    UNIFORM_BUFFER_SIZE = 4 * 16,  // a 4x4 matrix
    IMAGE_SIZE = 256,
    CHECK_SIZE = 32
};

static rc_gfx_buffer vertices_buffer;
static rc_gfx_render_pipeline pipeline;
static rc_gfx_texture depth_texture;
static rc_gfx_buffer uniform_buffer;
static rc_gfx_bind_group uniform_bind_group;
static rc_gfx_render_pass_desc render_pass_descriptor;
static rc_mat44f projection_matrix;
static double now;  // seconds


// A depth texture and a projection for the window's new size.
static void resize(void *user, rc_vec2i size)
{
    (void)user;

    if (!rc_gfx_texture_is_none(depth_texture)) {
        rc_gfx_texture_release(depth_texture);
    }

    depth_texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = {.x = size.x, .y = size.y},
        .format = RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS,
        .usage = RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT,
    });
    render_pass_descriptor.depth_stencil_attachment.view = rc_gfx_texture_view_make(depth_texture, NULL);

    float aspect = (float)size.x / (float)size.y;
    projection_matrix = rc_mat44f_make_perspective((2.0f * rc_pi_f32()) / 5.0f, aspect, 1.0f, 100.0f);
}


// The image on each face: a chequerboard that darkens from top to bottom.
static rc_image make_image(rc_arena *arena)
{
    rc_image image = rc_image_make(rc_vec2i_make(IMAGE_SIZE, IMAGE_SIZE), RC_PIXEL_FORMAT_RGBA8, arena);

    for (int32_t y = 0; y < IMAGE_SIZE; y++) {
        for (int32_t x = 0; x < IMAGE_SIZE; x++) {
            bool light = (x / CHECK_SIZE + y / CHECK_SIZE) % 2 == 0;
            uint32_t grey = (uint32_t)((light ? 255 : 127) - y / 4);

            rc_image_set(image, rc_vec2i_make(x, y), grey | grey << 8 | grey << 16 | 0xFF000000u);
        }
    }

    return image;
}


// Make the image and upload it into a texture.
static rc_gfx_texture make_cube_texture(void)
{
    rc_arena arena = rc_arena_make_default();
    rc_image image = make_image(&arena);
    rc_vec3i size = {.x = image.size.x, .y = image.size.y, .z = 1};
    rc_gfx_texture texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = size,
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .usage = RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | RC_GFX_TEXTURE_USAGE_COPY_DST,
    });

    rc_gfx_queue_write_texture(
        (rc_gfx_texel_copy_texture_info) {.texture = texture},
        image.pixels.view,
        (rc_gfx_texel_copy_buffer_layout) {.bytes_per_row = image.stride},
        size
    );
    rc_arena_release(&arena);
    return texture;
}


static void init(void *user)
{
    (void)user;

    if (!rc_gfx_init()) {
        rc_app_quit(1);
        return;
    }

    uint8_t presentation_format = rc_gfx_surface_preferred_format();

    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {.format = presentation_format});

    // Create a vertex buffer from the cube data.
    vertices_buffer = rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {
        .size = sizeof(cube_vertex_array),
        .usage = RC_GFX_BUFFER_USAGE_VERTEX,
        .mapped_at_creation = true,
    });
    rc_memcpy(rc_gfx_buffer_mapped_range(vertices_buffer).data, cube_vertex_array, sizeof(cube_vertex_array));
    rc_gfx_buffer_unmap(vertices_buffer);

    pipeline = rc_gfx_render_pipeline_make(&(rc_gfx_render_pipeline_desc) {
        .vertex = {
            .module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &basic_vert_wgsl}),
            .buffers = {{
                .array_stride = CUBE_VERTEX_SIZE,
                .attributes = {
                    {
                        // position
                        .shader_location = 0,
                        .offset = CUBE_POSITION_OFFSET,
                        .format = RC_GFX_VERTEX_FORMAT_FLOAT32X4,
                    },
                    {
                        // uv
                        .shader_location = 1,
                        .offset = CUBE_UV_OFFSET,
                        .format = RC_GFX_VERTEX_FORMAT_FLOAT32X2,
                    },
                },
            }},
        },
        .fragment = {
            .module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &sampleTextureMixColor_frag_wgsl}),
            .targets = {{.format = presentation_format}},
        },
        .primitive = {
            .topology = RC_GFX_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,

            // Backface culling since the cube is solid piece of geometry. Faces pointing away from
            // the camera will be occluded by faces pointing toward the camera.
            .cull_mode = RC_GFX_CULL_MODE_BACK,
        },

        // Enable depth testing so that the fragment closest to the camera is rendered in front.
        .depth_stencil = {
            .depth_write_enabled = true,
            .depth_compare = RC_GFX_COMPARE_FUNCTION_LESS,
            .format = RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS,
        },
    });

    uniform_buffer = rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {
        .size = UNIFORM_BUFFER_SIZE,
        .usage = RC_GFX_BUFFER_USAGE_UNIFORM | RC_GFX_BUFFER_USAGE_COPY_DST,
    });

    rc_gfx_texture cube_texture = make_cube_texture();

    // Create a sampler with linear filtering for smooth interpolation.
    rc_gfx_sampler sampler = rc_gfx_sampler_make(&(rc_gfx_sampler_desc) {
        .mag_filter = RC_GFX_FILTER_MODE_LINEAR,
        .min_filter = RC_GFX_FILTER_MODE_LINEAR,
    });

    uniform_bind_group = rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 0),
        .entries = {
            {.binding = 0, .resource = {.buffer = uniform_buffer}},
            {.binding = 1, .resource = {.sampler = sampler}},
            {.binding = 2, .resource = {.texture_view = rc_gfx_texture_view_make(cube_texture, NULL)}},
        },
    });

    render_pass_descriptor = (rc_gfx_render_pass_desc) {
        .color_attachments = {{
            // .view is assigned later

            .clear_value = {0.5f, 0.5f, 0.5f, 1.0f},
            .load_op = RC_GFX_LOAD_OP_CLEAR,
            .store_op = RC_GFX_STORE_OP_STORE,
        }},
        .depth_stencil_attachment = {
            // .view is assigned by resize

            .depth_clear_value = 1.0f,
            .depth_load_op = RC_GFX_LOAD_OP_CLEAR,
            .depth_store_op = RC_GFX_STORE_OP_STORE,
        },
    };
}


static rc_mat44f get_transformation_matrix(void)
{
    rc_vec3f axis = rc_vec3f_make((float)rc_sin(now), (float)rc_cos(now), 0.0f);
    rc_mat34f view_matrix = rc_mat34f_make(rc_mat33f_from_quatf(rc_quatf_make_angle_axis(1.0f, axis)), rc_vec3f_make(0.0f, 0.0f, -4.0f));

    return rc_mat44f_mul(projection_matrix, rc_mat44f_from_mat34f(view_matrix));
}


// Turn the cube, and render again at the next refresh.
static rc_app_next update(void *user, uint64_t elapsed)
{
    (void)user;
    now += (double)elapsed / 1e9;
    return RC_APP_NEXT_REFRESH;
}


static void render(void *user, rc_vec2i size, float fraction)
{
    (void)user;
    (void)size;
    (void)fraction;

    rc_mat44f transformation_matrix = get_transformation_matrix();

    rc_gfx_queue_write_buffer(uniform_buffer, 0, (rc_view_bytes) {
        .data = (const uint8_t *)&transformation_matrix,
        .num = sizeof(transformation_matrix),
    });
    render_pass_descriptor.color_attachments[0].view = rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), NULL);

    rc_gfx_command_encoder command_encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass_encoder = rc_gfx_command_encoder_begin_render_pass(command_encoder, &render_pass_descriptor);

    rc_gfx_render_pass_set_pipeline(pass_encoder, pipeline);
    rc_gfx_render_pass_set_bind_group(pass_encoder, 0, uniform_bind_group);
    rc_gfx_render_pass_set_vertex_buffer(pass_encoder, 0, vertices_buffer, 0, 0);
    rc_gfx_render_pass_draw(pass_encoder, CUBE_VERTEX_COUNT, 1, 0, 0);
    rc_gfx_render_pass_end(pass_encoder);
    rc_gfx_queue_submit(rc_gfx_command_encoder_finish(command_encoder));
}


static int32_t run(void)
{
    return rc_app_run(&(rc_app_desc) {
        .title = RC_STR("Textured cube"),
        .init = init,
        .resize = resize,
        .update = update,
        .render = render,
    });
}


RC_MAIN(run)
