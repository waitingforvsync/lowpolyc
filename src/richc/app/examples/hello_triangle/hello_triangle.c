// hello_triangle.c
//
// WebGPU's helloTriangle sample (https://webgpu.github.io/webgpu-samples/?sample=helloTriangle)
// in C: a red triangle on a cleared surface.
// It follows the sample's main.ts line for line; see ../LICENSE.webgpu-samples.txt.

#include "richc/app/app.h"
#include "richc/gfx/gfx.h"

#include "shaders/red.frag.wgsl.h"
#include "shaders/triangle.vert.wgsl.h"

static rc_gfx_render_pipeline pipeline;


static void init(void *user)
{
    (void)user;

    if (!rc_gfx_init()) {
        rc_app_quit(1);
        return;
    }

    uint8_t presentation_format = rc_gfx_surface_preferred_format();

    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {.format = presentation_format});

    pipeline = rc_gfx_render_pipeline_make(&(rc_gfx_render_pipeline_desc) {
        .vertex = {
            .module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &triangle_vert_wgsl}),
        },
        .fragment = {
            .module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &red_frag_wgsl}),
            .targets = {{.format = presentation_format}},
        },
        .primitive = {.topology = RC_GFX_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST},
    });
}


static void render(void *user, rc_vec2i size, float fraction)
{
    (void)user;
    (void)size;
    (void)fraction;

    rc_gfx_command_encoder command_encoder = rc_gfx_command_encoder_make();
    rc_gfx_texture_view texture_view = rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), NULL);
    rc_gfx_render_pass_desc render_pass_descriptor = {
        .color_attachments = {{
            .view = texture_view,
            .clear_value = {0, 0, 0, 0},  // clear to transparent
            .load_op = RC_GFX_LOAD_OP_CLEAR,
            .store_op = RC_GFX_STORE_OP_STORE,
        }},
    };

    rc_gfx_render_pass pass_encoder = rc_gfx_command_encoder_begin_render_pass(command_encoder, &render_pass_descriptor);
    rc_gfx_render_pass_set_pipeline(pass_encoder, pipeline);
    rc_gfx_render_pass_draw(pass_encoder, 3, 1, 0, 0);
    rc_gfx_render_pass_end(pass_encoder);

    rc_gfx_queue_submit(rc_gfx_command_encoder_finish(command_encoder));
}


static int32_t run(void)
{
    return rc_app_run(&(rc_app_desc) {
        .title = RC_STR("Hello triangle"),
        .init = init,
        .render = render,
    });
}


RC_MAIN(run)
