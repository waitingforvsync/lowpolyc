// rotating_cube.c
//
// WebGPU's rotatingCube sample (https://webgpu.github.io/webgpu-samples/?sample=rotatingCube) in
// C: a cube coloured by its positions, turning, with backface culling and a depth test. It follows
// the sample's main.ts, with two changes: the depth texture and the projection are made again
// when the window changes size, which the sample's canvas never does; and the time that turns the
// cube is what update has been given since it started, rather than Date.now(), so it starts from
// the same angle every time. See ../LICENSE.webgpu-samples.txt.

#include "../example.h"
#include "cube.h"

#include "richc/app/app.h"
#include "richc/gfx/gfx.h"
#include "richc/math/mat44f.h"
#include "richc/math/quatf.h"

#include "shaders/basic.vert.wgsl.h"
#include "shaders/vertexPositionColor.frag.wgsl.h"

enum {
    UNIFORM_BUFFER_SIZE = 4 * 16  // a 4x4 matrix
};

static rc_gfx_buffer vertices_buffer;
static rc_gfx_render_pipeline pipeline;
static rc_gfx_texture depth_texture;
static rc_gfx_buffer uniform_buffer;
static rc_gfx_bind_group uniform_bind_group;
static rc_gfx_render_pass_desc render_pass_descriptor;
static rc_vec2i depth_size;
static rc_mat44f projection_matrix;
static double now;  // seconds


// A depth texture and a projection for the window's size, if they are not for it already.
static void fit_to_window(void)
{
    rc_vec2i size = rc_app_size();

    if (rc_vec2i_is_equal(size, depth_size)) {
        return;
    }

    if (!rc_gfx_texture_is_none(depth_texture)) {
        rc_gfx_texture_release(depth_texture);
    }

    depth_texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = {.x = size.x, .y = size.y},
        .format = RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS,
        .usage = RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT,
    });
    render_pass_descriptor.depth_stencil_attachment.view = rc_gfx_texture_view_make(depth_texture, NULL);
    depth_size = size;

    float aspect = (float)size.x / (float)size.y;
    projection_matrix = rc_mat44f_make_perspective((2.0f * rc_pi_f32()) / 5.0f, aspect, 1.0f, 100.0f);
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
            .module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &vertexPositionColor_frag_wgsl}),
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

    uniform_bind_group = rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 0),
        .entries = {{.binding = 0, .resource = {.buffer = uniform_buffer}}},
    });

    render_pass_descriptor = (rc_gfx_render_pass_desc) {
        .color_attachments = {{
            // .view is assigned later

            .clear_value = {0.5f, 0.5f, 0.5f, 1.0f},
            .load_op = RC_GFX_LOAD_OP_CLEAR,
            .store_op = RC_GFX_STORE_OP_STORE,
        }},
        .depth_stencil_attachment = {
            // .view is assigned by fit_to_window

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
static uint64_t update(void *user, uint64_t elapsed)
{
    (void)user;
    now += (double)elapsed / 1e9;
    return 0;
}


static void render(void *user, float fraction)
{
    (void)user;
    (void)fraction;
    fit_to_window();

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


int32_t example_run(void)
{
    return rc_app_run(&(rc_app_desc) {
        .title = RC_STR("Rotating cube"),
        .init = init,
        .update = update,
        .render = render,
    });
}
