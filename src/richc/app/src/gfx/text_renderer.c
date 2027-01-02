// text_renderer.c
//
// Drawing text: a font's atlas on the GPU, and one instance for each quad, its corners made by the
// shader. rc_text_quads go to the GPU as they are.

#include "richc/gfx/text.h"

#include "gfx/recorded.h"
#include "shaders/text.wgsl.h"

enum {
    RC_TEXT_LEAST_CAPACITY = 1024   // quads
};

// The shader's Uniforms, whose size is a multiple of 16.
typedef struct rc_text_uniforms {
    rc_vec2f pixels_to_clip;
    float spread;
    float unused;
} rc_text_uniforms;

RC_STATIC_ASSERT(sizeof(rc_text_uniforms) == 16);


// ---- making ----

// A pipeline drawing to targets of format, over what is there, its colours premultiplied.
static rc_gfx_render_pipeline rc_text_pipeline_make(uint8_t format)
{
    rc_gfx_blend_component over = {
        .src_factor = RC_GFX_BLEND_FACTOR_ONE,
        .dst_factor = RC_GFX_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA
    };
    rc_gfx_shader_module module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &text_wgsl});
    rc_gfx_render_pipeline pipeline = rc_gfx_render_pipeline_make(&(rc_gfx_render_pipeline_desc) {
        .vertex = {
            .module = module,
            .buffers = {{
                .array_stride = sizeof(rc_text_quad),
                .step_mode = RC_GFX_VERTEX_STEP_MODE_INSTANCE,
                .attributes = {
                    {.format = RC_GFX_VERTEX_FORMAT_FLOAT32X4, .offset = offsetof(rc_text_quad, box), .shader_location = 0},
                    {.format = RC_GFX_VERTEX_FORMAT_FLOAT32X4, .offset = offsetof(rc_text_quad, texels), .shader_location = 1},
                    {.format = RC_GFX_VERTEX_FORMAT_FLOAT32X4, .offset = offsetof(rc_text_quad, color), .shader_location = 2},
                    {.format = RC_GFX_VERTEX_FORMAT_FLOAT32, .offset = offsetof(rc_text_quad, thickening), .shader_location = 3}
                }
            }}
        },
        .fragment = {.module = module, .targets = {{.format = format, .blend = {.color = over, .alpha = over}}}},
        .primitive = {.topology = RC_GFX_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP}
    });

    rc_gfx_shader_module_release(module);
    return pipeline;
}


// A texture holding atlas.
static rc_gfx_texture rc_text_atlas_make(rc_image atlas)
{
    rc_vec3i size = rc_vec3i_from_vec2i(atlas.size, 1);
    rc_gfx_texture texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = size,
        .format = RC_GFX_TEXTURE_FORMAT_R8_UNORM,
        .usage = RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | RC_GFX_TEXTURE_USAGE_COPY_DST
    });

    rc_gfx_queue_write_texture((rc_gfx_texel_copy_texture_info) {.texture = texture}, atlas.pixels.view,
                               (rc_gfx_texel_copy_buffer_layout) {.bytes_per_row = atlas.stride}, size);
    return texture;
}


// A buffer of the shader's uniforms for a font of spread. Drawing sets its pixels_to_clip.
static rc_gfx_buffer rc_text_uniforms_make(float spread)
{
    rc_text_uniforms uniforms = {.spread = spread};
    rc_gfx_buffer buffer = rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {
        .size = sizeof(uniforms),
        .usage = RC_GFX_BUFFER_USAGE_UNIFORM | RC_GFX_BUFFER_USAGE_COPY_DST
    });

    rc_gfx_queue_write_buffer(buffer, 0, rc_view_bytes_from_ptr((const uint8_t *)&uniforms, sizeof(uniforms)));
    return buffer;
}


// A buffer with room for capacity quads.
static rc_gfx_buffer rc_text_quads_make(uint32_t capacity)
{
    return rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {
        .size = capacity * (uint32_t)sizeof(rc_text_quad),
        .usage = RC_GFX_BUFFER_USAGE_VERTEX | RC_GFX_BUFFER_USAGE_COPY_DST
    });
}


rc_text_renderer rc_text_renderer_make(const rc_font *font, rc_image atlas, uint8_t format)
{
    RC_ASSERT(atlas.size.x > 0 && atlas.format == RC_PIXEL_FORMAT_R8);
    RC_ASSERT(rc_vec2i_is_equal(atlas.size, font->atlas_size));

    rc_gfx_render_pipeline pipeline = rc_text_pipeline_make(format);
    rc_gfx_texture texture = rc_text_atlas_make(atlas);
    rc_gfx_buffer uniforms = rc_text_uniforms_make(font->spread);
    rc_gfx_sampler sampler = rc_gfx_sampler_make(&(rc_gfx_sampler_desc) {
        .mag_filter = RC_GFX_FILTER_MODE_LINEAR,
        .min_filter = RC_GFX_FILTER_MODE_LINEAR
    });
    rc_gfx_bind_group bind_group = rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 0),
        .entries = {
            {.binding = 0, .resource = {.buffer = uniforms}},
            {.binding = 1, .resource = {.texture_view = rc_gfx_texture_view_make(texture, NULL)}},
            {.binding = 2, .resource = {.sampler = sampler}}
        }
    });

    return (rc_text_renderer) {
        .pipeline_ = pipeline,
        .sampler_ = sampler,
        .atlas_ = texture,
        .uniforms_ = uniforms,
        .bind_group_ = bind_group,
        .quads_ = rc_text_quads_make(RC_TEXT_LEAST_CAPACITY),
        .capacity_ = RC_TEXT_LEAST_CAPACITY
    };
}


void rc_text_renderer_release(rc_text_renderer *renderer)
{
    rc_gfx_bind_group_release(renderer->bind_group_);
    rc_gfx_buffer_release(renderer->quads_);
    rc_gfx_buffer_release(renderer->uniforms_);
    rc_gfx_texture_release(renderer->atlas_);
    rc_gfx_sampler_release(renderer->sampler_);
    rc_gfx_render_pipeline_release(renderer->pipeline_);
    *renderer = (rc_text_renderer) {0};
}


// ---- drawing ----

// Have renderer's buffer hold at least count quads, replacing it if it can't.
static void rc_text_renderer_reserve(rc_text_renderer *renderer, uint32_t count)
{
    if (count <= renderer->capacity_) {
        return;
    }

    renderer->capacity_ = rc_max_u32(count, renderer->capacity_ * 2);
    rc_gfx_buffer_release(renderer->quads_);
    renderer->quads_ = rc_text_quads_make(renderer->capacity_);
}


void rc_text_renderer_draw(rc_text_renderer *renderer, rc_gfx_render_pass pass, rc_view_text_quad quads, rc_vec2i size)
{
    if (quads.num == 0) {
        return;
    }

    // What this renderer drew before must be submitted first, or it would draw these quads instead,
    // and at this size, as it uses the uniforms whenever it uses the quads
    RC_ASSERT(!rc_gfx_buffer_is_recorded(renderer->quads_));

    rc_vec2f pixels_to_clip = rc_vec2f_make(2.0f / (float)size.x, -2.0f / (float)size.y);

    rc_text_renderer_reserve(renderer, quads.num);
    rc_gfx_queue_write_buffer(renderer->quads_, 0,
                              rc_view_bytes_from_ptr((const uint8_t *)quads.data, quads.num * (uint32_t)sizeof(rc_text_quad)));
    rc_gfx_queue_write_buffer(renderer->uniforms_, offsetof(rc_text_uniforms, pixels_to_clip),
                              rc_view_bytes_from_ptr((const uint8_t *)&pixels_to_clip, sizeof(pixels_to_clip)));

    rc_gfx_render_pass_set_pipeline(pass, renderer->pipeline_);
    rc_gfx_render_pass_set_bind_group(pass, 0, renderer->bind_group_);
    rc_gfx_render_pass_set_vertex_buffer(pass, 0, renderer->quads_, 0, 0);
    rc_gfx_render_pass_draw(pass, 4, quads.num, 0, 0);
}
