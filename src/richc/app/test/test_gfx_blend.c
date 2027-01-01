// test_gfx_blend.c
//
// Pixel tests for gfx's blending, write masks and blend constant, on a device with no window
// (src/gfx/headless.h). As in test_gfx.c, they draw to the surface and read its pixels back, and
// skip where there is no GL.
//
// Most clear the target to one colour, dst, then draw another, src, over all of it. What should
// come of that is worked out here from WebGPU's tables of factors and operations.

#include "gfx_test.h"

#include "gfx/headless.h"
#include "gfx/present.h"
#include "richc/gfx/gfx.h"
#include "richc/test.h"
#include "shaders/blend.wgsl.h"

// The colours blended, such that no two factors come to the same, and dst is whole bytes
static const rc_gfx_color src = {0.3f, 0.5f, 0.9f, 0.35f};
static const rc_gfx_color dst = {0.8f, 0.4f, 0.2f, 0.6f};
static const rc_gfx_color constant = {0.1f, 0.6f, 0.7f, 0.4f};

// Replaces what is there, as no blending does, but by blending.
static const rc_gfx_blend_component replace = {.operation = RC_GFX_BLEND_OPERATION_ADD};

RC_TEST_GROUP_DATA(gfx_blend) {
    rc_arena arena;
};


RC_TEST_GROUP_INIT(gfx_blend, fix)
{
    if (!rc_gfx_init_headless(rc_vec2i_make(SIZE, SIZE))) {
        rc_test_skip(RC_STR("no GL to draw with here"));
    }

    fix->arena = rc_arena_make_default();
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .view_formats = {RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB}
    });
}


RC_TEST_GROUP_DEINIT(gfx_blend, fix)
{
    rc_arena_release(&fix->arena);
    rc_gfx_deinit();
}


// ---- drawing ----

// The pipeline drawing to target with the shader's entry point called fragment.
static rc_gfx_render_pipeline pipeline_make(rc_gfx_color_target_state target, rc_str fragment)
{
    rc_gfx_shader_module module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &blend_wgsl});
    rc_gfx_render_pipeline pipeline = rc_gfx_render_pipeline_make(&(rc_gfx_render_pipeline_desc) {
        .vertex = {.module = module},
        .fragment = {.module = module, .entry_point = fragment, .targets = {target}}
    });

    rc_gfx_shader_module_release(module);
    return pipeline;
}


// The pipeline drawing to targets of format, with blend for both colour and alpha.
static rc_gfx_render_pipeline blending_both(uint8_t format, rc_gfx_blend_component blend)
{
    return pipeline_make((rc_gfx_color_target_state) {.format = format, .blend = {.color = blend, .alpha = blend}}, RC_STR("fs"));
}


// The pipeline drawing to the surface with blend.
static rc_gfx_render_pipeline blending(rc_gfx_blend_state blend)
{
    return pipeline_make((rc_gfx_color_target_state) {.format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, .blend = blend}, RC_STR("fs"));
}


// Draw colour over everything in pass with pipeline.
static void draw(rc_gfx_render_pass pass, rc_gfx_render_pipeline pipeline, rc_gfx_color colour)
{
    rc_gfx_buffer buffer = rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {
        .size = sizeof(colour),
        .usage = RC_GFX_BUFFER_USAGE_UNIFORM | RC_GFX_BUFFER_USAGE_COPY_DST
    });

    rc_gfx_queue_write_buffer(buffer, 0, (rc_view_bytes) {.data = (const uint8_t *)&colour, .num = sizeof(colour)});
    rc_gfx_render_pass_set_pipeline(pass, pipeline);
    rc_gfx_render_pass_set_bind_group(pass, 0, rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(pipeline, 0),
        .entries = {{.binding = 0, .resource = {.buffer = buffer}}}
    }));
    rc_gfx_render_pass_draw(pass, 3, 1, 0, 0);
}


// Start a pass on the surface, seen as format (0: its own), cleared to colour.
static rc_gfx_render_pass begin(rc_gfx_command_encoder encoder, uint8_t format, rc_gfx_color colour)
{
    rc_gfx_texture_view_desc view = {.format = format};

    return rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{.view = rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), &view), .clear_value = colour}}
    });
}


// The surface's pixels, all alike, after clearing it to dst and drawing src with pipeline, with
// the blend constant set to constant.
static rc_vec4f drawn(rc_gfx_render_pipeline pipeline, rc_arena *arena)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin(encoder, 0, dst);

    rc_gfx_render_pass_set_blend_constant(pass, constant);
    draw(pass, pipeline, src);
    rc_gfx_render_pass_end(pass);
    submit(encoder);
    return pixel(rc_gfx_read_surface(arena), SIZE / 2, SIZE / 2);
}


// ---- what WebGPU says ----

// a's channels times b's.
static rc_gfx_color times(rc_gfx_color a, rc_gfx_color b)
{
    return (rc_gfx_color) {a.r * b.r, a.g * b.g, a.b * b.b, a.a * b.a};
}


// 1 less each of a's channels.
static rc_gfx_color one_minus(rc_gfx_color a)
{
    return (rc_gfx_color) {1.0f - a.r, 1.0f - a.g, 1.0f - a.b, 1.0f - a.a};
}


// All four channels a.
static rc_gfx_color all(float a)
{
    return (rc_gfx_color) {a, a, a, a};
}


// What an rc_gfx_blend_factor other than NONE stands for, from WebGPU's table.
static rc_gfx_color factor_value(uint32_t factor)
{
    float saturated = rc_min_f32(src.a, 1.0f - dst.a);

    switch ((rc_gfx_blend_factor)factor) {
        case RC_GFX_BLEND_FACTOR_ZERO:
            return all(0.0f);
        case RC_GFX_BLEND_FACTOR_ONE:
            return all(1.0f);
        case RC_GFX_BLEND_FACTOR_SRC:
            return src;
        case RC_GFX_BLEND_FACTOR_ONE_MINUS_SRC:
            return one_minus(src);
        case RC_GFX_BLEND_FACTOR_SRC_ALPHA:
            return all(src.a);
        case RC_GFX_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA:
            return all(1.0f - src.a);
        case RC_GFX_BLEND_FACTOR_DST:
            return dst;
        case RC_GFX_BLEND_FACTOR_ONE_MINUS_DST:
            return one_minus(dst);
        case RC_GFX_BLEND_FACTOR_DST_ALPHA:
            return all(dst.a);
        case RC_GFX_BLEND_FACTOR_ONE_MINUS_DST_ALPHA:
            return all(1.0f - dst.a);
        case RC_GFX_BLEND_FACTOR_SRC_ALPHA_SATURATED:
            return (rc_gfx_color) {saturated, saturated, saturated, 1.0f};
        case RC_GFX_BLEND_FACTOR_CONSTANT:
            return constant;
        case RC_GFX_BLEND_FACTOR_ONE_MINUS_CONSTANT:
            return one_minus(constant);
        default:
            RC_UNREACHABLE();
    }
}


// value, clamped to 0 to 1, as a byte.
static float as_byte(float value)
{
    return 255.0f * rc_max_f32(0.0f, rc_min_f32(value, 1.0f));
}


// colour's channels, clamped to 0 to 1, as bytes.
static rc_vec4f as_bytes(rc_gfx_color colour)
{
    return rc_vec4f_make(as_byte(colour.r), as_byte(colour.g), as_byte(colour.b), as_byte(colour.a));
}


// ---- factors and operations ----

RC_TEST_STEP(gfx_blend, every_factor_multiplies_src_and_dst, fix)
{
    // Each factor on its own side, the other's being zero, and the same for colour and alpha
    for (uint32_t i = RC_GFX_BLEND_FACTOR_ZERO; i <= RC_GFX_BLEND_FACTOR_ONE_MINUS_CONSTANT; i++) {
        rc_gfx_blend_component of_src = {.src_factor = (uint8_t)i, .dst_factor = RC_GFX_BLEND_FACTOR_ZERO};
        rc_gfx_blend_component of_dst = {.src_factor = RC_GFX_BLEND_FACTOR_ZERO, .dst_factor = (uint8_t)i};
        rc_gfx_color value = factor_value(i);

        check_close(drawn(blending((rc_gfx_blend_state) {.color = of_src, .alpha = of_src}), &fix->arena), as_bytes(times(src, value)));
        check_close(drawn(blending((rc_gfx_blend_state) {.color = of_dst, .alpha = of_dst}), &fix->arena), as_bytes(times(dst, value)));
    }
}


// dst and src combined by an rc_gfx_blend_operation, with factors of ONE.
static float combined(uint32_t operation, float s, float d)
{
    switch ((rc_gfx_blend_operation)operation) {
        case RC_GFX_BLEND_OPERATION_ADD:
            return s + d;
        case RC_GFX_BLEND_OPERATION_SUBTRACT:
            return s - d;
        case RC_GFX_BLEND_OPERATION_REVERSE_SUBTRACT:
            return d - s;
        case RC_GFX_BLEND_OPERATION_MIN:
            return rc_min_f32(s, d);
        case RC_GFX_BLEND_OPERATION_MAX:
            return rc_max_f32(s, d);
        default:
            RC_UNREACHABLE();
    }
}


RC_TEST_STEP(gfx_blend, colour_and_alpha_each_have_an_operation, fix)
{
    for (uint32_t c = RC_GFX_BLEND_OPERATION_ADD; c <= RC_GFX_BLEND_OPERATION_MAX; c++) {
        for (uint32_t a = RC_GFX_BLEND_OPERATION_ADD; a <= RC_GFX_BLEND_OPERATION_MAX; a++) {
            rc_gfx_blend_state blend = {
                .color = {.operation = (uint8_t)c, .dst_factor = RC_GFX_BLEND_FACTOR_ONE},
                .alpha = {.operation = (uint8_t)a, .dst_factor = RC_GFX_BLEND_FACTOR_ONE}
            };
            rc_gfx_color expected = {
                combined(c, src.r, dst.r), combined(c, src.g, dst.g), combined(c, src.b, dst.b), combined(a, src.a, dst.a)
            };

            check_close(drawn(blending(blend), &fix->arena), as_bytes(expected));
        }
    }
}


RC_TEST_STEP(gfx_blend, colour_and_alpha_each_have_factors, fix)
{
    // The usual blending of unmultiplied colours, whose alpha adds up differently
    rc_gfx_blend_state over = {
        .color = {.src_factor = RC_GFX_BLEND_FACTOR_SRC_ALPHA, .dst_factor = RC_GFX_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA},
        .alpha = {.src_factor = RC_GFX_BLEND_FACTOR_ONE, .dst_factor = RC_GFX_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA}
    };
    rc_gfx_color expected = {
        src.r * src.a + dst.r * (1.0f - src.a),
        src.g * src.a + dst.g * (1.0f - src.a),
        src.b * src.a + dst.b * (1.0f - src.a),
        src.a + dst.a * (1.0f - src.a)
    };

    check_close(drawn(blending(over), &fix->arena), as_bytes(expected));
}


RC_TEST_STEP(gfx_blend, left_out_fields_replace_what_is_there, fix)
{
    check_close(drawn(blending((rc_gfx_blend_state) {0}), &fix->arena), as_bytes(src));
    check_close(drawn(blending((rc_gfx_blend_state) {.color = replace, .alpha = replace}), &fix->arena), as_bytes(src));
}


RC_TEST_STEP(gfx_blend, floats_blend_past_1, fix)
{
    rc_gfx_blend_component add = {.dst_factor = RC_GFX_BLEND_FACTOR_ONE};
    rc_gfx_blend_component take = {.operation = RC_GFX_BLEND_OPERATION_REVERSE_SUBTRACT, .dst_factor = RC_GFX_BLEND_FACTOR_ONE};
    rc_gfx_render_pipeline adding = blending_both(RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT, add);
    rc_gfx_render_pipeline taking = blending_both(RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT, take);

    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {.format = RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT});

    // 0.8 + 0.8 - 1.2 is 0.4, but 0 if the sum were clamped to 1
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin(encoder, 0, all(0.8f));

    draw(pass, adding, all(0.8f));
    draw(pass, taking, all(1.2f));
    rc_gfx_render_pass_end(pass);
    submit(encoder);
    RC_CHECK_TRUE(rc_gfx_present());
    check_close(pixel(rc_gfx_read_window(&fix->arena), 0, 0), rc_vec4f_make(102.0f, 102.0f, 102.0f, 255.0f));
}


RC_TEST_STEP(gfx_blend, an_srgb_view_blends_in_linear, fix)
{
    rc_gfx_blend_component half = {.src_factor = RC_GFX_BLEND_FACTOR_CONSTANT, .dst_factor = RC_GFX_BLEND_FACTOR_ONE_MINUS_CONSTANT};
    rc_gfx_render_pipeline pipeline = blending_both(RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB, half);
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin(encoder, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB, all(0.0f));

    // Half way from black to white is linear 0.5, sRGB's 187.5; alpha is linear either way
    rc_gfx_render_pass_set_blend_constant(pass, all(0.5f));
    draw(pass, pipeline, all(1.0f));
    rc_gfx_render_pass_end(pass);
    submit(encoder);
    check_close(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), rc_vec4f_make(187.5f, 187.5f, 187.5f, 127.5f));
}


// ---- the blend constant ----

RC_TEST_STEP(gfx_blend, the_constant_is_set_for_draws_after_it_and_starts_as_zeros, fix)
{
    rc_gfx_blend_component add = {.src_factor = RC_GFX_BLEND_FACTOR_CONSTANT, .dst_factor = RC_GFX_BLEND_FACTOR_ONE};
    rc_gfx_render_pipeline pipeline = blending((rc_gfx_blend_state) {.color = add, .alpha = add});

    // The second pass starts from zeros again, whatever the first set
    for (uint32_t i = 0; i < 2; i++) {
        rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
        rc_gfx_render_pass pass = begin(encoder, 0, all(0.0f));

        draw(pass, pipeline, all(1.0f));
        rc_gfx_render_pass_set_blend_constant(pass, (rc_gfx_color) {0.2f, 0.0f, 0.0f, 0.0f});
        draw(pass, pipeline, all(1.0f));
        rc_gfx_render_pass_set_blend_constant(pass, (rc_gfx_color) {0.0f, 0.4f, 0.0f, 0.6f});
        draw(pass, pipeline, all(1.0f));
        rc_gfx_render_pass_end(pass);
        submit(encoder);
        check_close(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), rc_vec4f_make(51.0f, 102.0f, 0.0f, 153.0f));
    }
}


// ---- write masks ----

// What the surface holds after drawing src over dst, unblended, with write_mask.
static rc_vec4f masked(uint32_t write_mask, rc_arena *arena)
{
    rc_gfx_color_target_state target = {.format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM, .write_mask = write_mask};

    return drawn(pipeline_make(target, RC_STR("fs")), arena);
}


RC_TEST_STEP(gfx_blend, a_write_mask_keeps_the_channels_it_leaves_out, fix)
{
    check_close(masked(0, &fix->arena), as_bytes(src));
    check_close(masked(RC_GFX_COLOR_WRITE_NOTHING, &fix->arena), as_bytes(dst));
    for (uint32_t mask = 1; mask <= RC_GFX_COLOR_WRITE_ALL; mask++) {
        rc_gfx_color expected = {
            mask & RC_GFX_COLOR_WRITE_RED ? src.r : dst.r,
            mask & RC_GFX_COLOR_WRITE_GREEN ? src.g : dst.g,
            mask & RC_GFX_COLOR_WRITE_BLUE ? src.b : dst.b,
            mask & RC_GFX_COLOR_WRITE_ALPHA ? src.a : dst.a
        };

        check_close(masked(mask, &fix->arena), as_bytes(expected));
    }
}


RC_TEST_STEP(gfx_blend, a_shader_need_not_write_what_nothing_keeps, fix)
{
    rc_gfx_render_pipeline pipeline = pipeline_make((rc_gfx_color_target_state) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .write_mask = RC_GFX_COLOR_WRITE_NOTHING
    }, RC_STR("fs_nothing"));
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin(encoder, 0, dst);

    rc_gfx_render_pass_set_pipeline(pass, pipeline);
    rc_gfx_render_pass_draw(pass, 3, 1, 0, 0);
    rc_gfx_render_pass_end(pass);
    submit(encoder);
    check_close(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), as_bytes(dst));
}


// ---- what doesn't carry over ----

// Clear the surface to dst and draw src with a pipeline that keeps dst's colours by blending, and
// its alpha by not writing it.
static void draw_keeping_everything(void)
{
    rc_gfx_blend_component keep = {.src_factor = RC_GFX_BLEND_FACTOR_ZERO, .dst_factor = RC_GFX_BLEND_FACTOR_ONE};
    rc_gfx_render_pipeline pipeline = pipeline_make((rc_gfx_color_target_state) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .blend = {.color = keep, .alpha = replace},
        .write_mask = RC_GFX_COLOR_WRITE_ALL & ~(uint32_t)RC_GFX_COLOR_WRITE_ALPHA
    }, RC_STR("fs"));
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = begin(encoder, 0, dst);

    draw(pass, pipeline, src);
    rc_gfx_render_pass_end(pass);
    submit(encoder);
}


RC_TEST_STEP(gfx_blend, the_next_pipeline_blends_only_as_it_says, fix)
{
    draw_keeping_everything();
    check_close(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), as_bytes(dst));
    check_close(drawn(blending((rc_gfx_blend_state) {0}), &fix->arena), as_bytes(src));
}


RC_TEST_STEP(gfx_blend, clears_are_not_masked, fix)
{
    draw_keeping_everything();

    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();

    rc_gfx_render_pass_end(begin(encoder, 0, src));
    submit(encoder);
    check_close(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), as_bytes(src));
}


RC_TEST_STEP(gfx_blend, copies_between_twins_are_not_blended_or_masked, fix)
{
    draw_keeping_everything();

    // Loading through the sRGB view copies the contents across, with a draw of the backend's own
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_texture_view_desc srgb = {.format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB};

    rc_gfx_render_pass_end(rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{
            .view = rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), &srgb),
            .load_op = RC_GFX_LOAD_OP_LOAD
        }}
    }));
    submit(encoder);
    check_close(pixel(rc_gfx_read_surface(&fix->arena), 0, 0), as_bytes(dst));
}


RC_TEST_STEP(gfx_blend, present_is_not_blended_or_masked, fix)
{
    // A frame of black first, which the window would keep some of
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .alpha_mode = RC_GFX_ALPHA_MODE_PREMULTIPLIED
    });
    (void)rc_gfx_surface_current_texture();
    RC_CHECK_TRUE(rc_gfx_present());
    draw_keeping_everything();
    RC_CHECK_TRUE(rc_gfx_present());
    check_close(pixel(rc_gfx_read_window(&fix->arena), 0, 0), as_bytes(dst));

    // And converting, which is a draw: linear 0.4 at an alpha of 1 is sRGB's 169.6
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {
        .format = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
        .color_space = RC_GFX_COLOR_SPACE_SRGB_LINEAR
    });
    draw_keeping_everything();
    RC_CHECK_TRUE(rc_gfx_present());
    check_close(pixel(rc_gfx_read_window(&fix->arena), 0, 0), rc_vec4f_make(231.1f, 169.6f, 123.6f, 255.0f));
}
