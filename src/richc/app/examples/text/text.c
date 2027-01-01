// text.c
//
// Text in richc's built-in font, in several sizes and colours, with a line that stays in the middle
// of the window, and the font's atlas, which all of it is drawn from.

#include "richc/app/app.h"
#include "richc/font/roboto.h"
#include "richc/gfx/text.h"

#include "shaders/atlas.wgsl.h"

static const rc_gfx_color white = {1.0f, 1.0f, 1.0f, 1.0f};
static const rc_gfx_color yellow = {1.0f, 0.6f, 0.05f, 1.0f};
static const rc_gfx_color blue = {0.1f, 0.4f, 1.0f, 1.0f};

static rc_arena app_arena;
static rc_arena frame_arena;
static rc_font font;
static rc_text_renderer renderer;
static uint8_t view_format;  // rc_gfx_texture_format

// What shows the atlas
static rc_gfx_render_pipeline atlas_pipeline;
static rc_gfx_buffer atlas_uniform_buffer;
static rc_gfx_bind_group atlas_bind_group;

// atlas.wgsl's Uniforms.
typedef struct atlas_uniforms {
    rc_vec2f corner;
    rc_vec2f target_size;
} atlas_uniforms;


// A texture of atlas, to show. The renderer has its own, to draw with.
static rc_gfx_texture make_atlas_texture(rc_image atlas)
{
    rc_vec3i size = rc_vec3i_make(atlas.size.x, atlas.size.y, 1);
    rc_gfx_texture texture = rc_gfx_texture_make(&(rc_gfx_texture_desc) {
        .size = size,
        .format = RC_GFX_TEXTURE_FORMAT_R8_UNORM,
        .usage = RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | RC_GFX_TEXTURE_USAGE_COPY_DST,
    });

    rc_gfx_queue_write_texture(
        (rc_gfx_texel_copy_texture_info) {.texture = texture},
        atlas.pixels.view,
        (rc_gfx_texel_copy_buffer_layout) {.bytes_per_row = atlas.stride},
        size
    );
    return texture;
}


// Make what shows atlas.
static void make_atlas_view(rc_image atlas)
{
    rc_gfx_shader_module module = rc_gfx_shader_module_make(&(rc_gfx_shader_module_desc) {.package = &atlas_wgsl});

    atlas_pipeline = rc_gfx_render_pipeline_make(&(rc_gfx_render_pipeline_desc) {
        .vertex = {.module = module},
        .fragment = {.module = module, .targets = {{.format = view_format}}},
        .primitive = {.topology = RC_GFX_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP},
    });
    atlas_uniform_buffer = rc_gfx_buffer_make(&(rc_gfx_buffer_desc) {
        .size = sizeof(atlas_uniforms),
        .usage = RC_GFX_BUFFER_USAGE_UNIFORM | RC_GFX_BUFFER_USAGE_COPY_DST,
    });
    atlas_bind_group = rc_gfx_bind_group_make(&(rc_gfx_bind_group_desc) {
        .layout = rc_gfx_render_pipeline_bind_group_layout(atlas_pipeline, 0),
        .entries = {
            {.binding = 0, .resource = {.buffer = atlas_uniform_buffer}},
            {.binding = 1, .resource = {.texture_view = rc_gfx_texture_view_make(make_atlas_texture(atlas), NULL)}},
        },
    });
}


// Build the font, a renderer for it, and what shows its atlas. Only the font's tables are kept.
static void make_text(void)
{
    static const rc_codepoint_range codepoints[] = {RC_CODEPOINTS_WINDOWS_1252};
    rc_font_desc desc = {.size = 32.0f, .codepoints = RC_VIEW(codepoints)};
    rc_font_result built = rc_font_make(rc_font_roboto(), &desc, &app_arena, frame_arena);

    RC_PANIC(built.error == RC_FONT_ERROR_NONE);
    font = built.font;
    renderer = rc_text_renderer_make(&font, built.atlas, view_format);
    make_atlas_view(built.atlas);
    rc_arena_restore(&app_arena, built.atlas_mark);
}


static void init(void *user)
{
    (void)user;

    if (!rc_gfx_init()) {
        rc_app_quit(1);
        return;
    }

    // Draw in linear colour, through an sRGB view
    uint8_t format = rc_gfx_surface_preferred_format();
    bool is_bgra = format == RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM;

    view_format = is_bgra ? RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB : RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB;
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {.format = format, .view_formats = {view_format}});

    app_arena = rc_arena_make_default();
    frame_arena = rc_arena_make_default();
    make_text();
}


// A heading, and a paragraph with some of its words in another colour.
static void write_paragraph(rc_array_text_quad *quads)
{
    rc_text_pen pen = {.origin = {40.0f, 80.0f}, .size = 56.0f, .color = yellow};

    rc_text_append(quads, &pen, &font, RC_STR("Hello, text!\n"), &frame_arena);
    pen.size = 24.0f;
    pen.color = white;
    rc_text_append(quads, &pen, &font, RC_STR("One font draws every size, and "), &frame_arena);
    pen.color = blue;
    rc_text_append(quads, &pen, &font, RC_STR("any colour"), &frame_arena);
    pen.color = white;
    rc_text_append(quads, &pen, &font, RC_STR(".\nAccents work too: "), &frame_arena);

    // A cafe with an acute accent, naive with a diaeresis, and Angstrom with a ring and an umlaut
    rc_text_append(quads, &pen, &font, RC_STR(u8"caf\u00e9, na\u00efve, \u00c5ngstr\u00f6m.\n"), &frame_arena);
}


// The same line at a few sizes, the biggest first, as each newline is as high as the line it ends.
static void write_sizes(rc_array_text_quad *quads)
{
    static const float sizes[] = {48.0f, 32.0f, 24.0f, 16.0f, 12.0f};
    rc_text_pen pen = {.origin = {40.0f, 260.0f}, .color = white};

    for (uint32_t i = 0; i < RC_COUNT(sizes); i++) {
        pen.size = sizes[i];
        rc_text_append(quads, &pen, &font, RC_STR("The quick brown fox jumps over the lazy dog\n"), &frame_arena);
    }
}


// A line in the middle of the window's bottom edge.
static void write_footer(rc_array_text_quad *quads, rc_vec2i size)
{
    rc_str text = RC_STR("Resize the window, and this stays in the middle");
    rc_box2f bounds = rc_text_bounds(&font, text, 20.0f);
    float left = ((float)size.x - rc_box2f_size(bounds).x) / 2.0f;
    rc_text_pen pen = {.origin = {left, (float)size.y - 20.0f}, .size = 20.0f, .color = blue};

    rc_text_append(quads, &pen, &font, text, &frame_arena);
}


// Draw the atlas in the bottom right of the window, above the footer.
static void draw_atlas(rc_gfx_render_pass pass, rc_vec2i size)
{
    atlas_uniforms uniforms = {
        .corner = {(float)(size.x - font.atlas_size.x - 40), (float)(size.y - font.atlas_size.y - 60)},
        .target_size = rc_vec2f_from_vec2i(size),
    };

    rc_gfx_queue_write_buffer(atlas_uniform_buffer, 0, rc_view_bytes_from_ptr((const uint8_t *)&uniforms, sizeof(uniforms)));
    rc_gfx_render_pass_set_pipeline(pass, atlas_pipeline);
    rc_gfx_render_pass_set_bind_group(pass, 0, atlas_bind_group);
    rc_gfx_render_pass_draw(pass, 4, 1, 0, 0);
}


// Nothing moves, so sleep until the window changes.
static rc_app_next update(void *user, uint64_t elapsed)
{
    (void)user;
    (void)elapsed;
    return RC_APP_NEXT_EVENT;
}


static void render(void *user, rc_vec2i size, float fraction)
{
    (void)user;
    (void)fraction;

    rc_arena_reset(&frame_arena);

    rc_array_text_quad quads = rc_array_text_quad_make(1000, &frame_arena);

    write_paragraph(&quads);
    write_sizes(&quads);
    write_footer(&quads, size);

    rc_gfx_texture surface = rc_gfx_surface_current_texture();
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{
            .view = rc_gfx_texture_view_make(surface, &(rc_gfx_texture_view_desc) {.format = view_format}),
            .clear_value = {0.01f, 0.01f, 0.015f, 1.0f},
        }},
    });

    draw_atlas(pass, size);
    rc_text_renderer_draw(&renderer, pass, quads.view, size);
    rc_gfx_render_pass_end(pass);
    rc_gfx_queue_submit(rc_gfx_command_encoder_finish(encoder));
}


// The GPU objects go with the device, which richc releases after this.
static void deinit(void *user)
{
    (void)user;
    rc_arena_release(&frame_arena);
    rc_arena_release(&app_arena);
}


static int32_t run(void)
{
    return rc_app_run(&(rc_app_desc) {
        .title = RC_STR("Text"),
        .init = init,
        .update = update,
        .render = render,
        .deinit = deinit,
    });
}


RC_MAIN(run)
