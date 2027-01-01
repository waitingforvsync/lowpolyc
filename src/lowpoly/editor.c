// editor.c
//
// The mesh editor's top level. For now it clears the window to one of two colours, which space
// swaps between, and writes its status in the corner.

#include "editor.h"

#include "richc/app/app.h"
#include "richc/time.h"

#include "status.h"

// The editor's state.
typedef struct editor {
    rc_arena arena;        // what lives as long as the editor does
    rc_arena frame_arena;  // what lasts a frame
    status status;
    uint64_t render_time;  // nanoseconds the last render took, or 0 before the first
    bool alt_colour;       // which of the two colours to clear to
    uint8_t view_format;   // what it draws to the window through, an rc_gfx_texture_format
} editor;

// On wasm, rc_app_run returns before the first render, so the state cannot live on the stack.
static editor the_editor;

// The colour to clear the window to. The editor draws through an sRGB view, so colours are linear:
// these are sRGB's (0.10, 0.20, 0.45) blue and 0.12 grey, decoded.
static rc_gfx_color editor_clear_colour(const editor *ed)
{
    if (ed->alt_colour) {
        return (rc_gfx_color) {.r = 0.01003f, .g = 0.03310f, .b = 0.1706f, .a = 1.0f};
    }

    return (rc_gfx_color) {.r = 0.01341f, .g = 0.01341f, .b = 0.01341f, .a = 1.0f};
}


// The sRGB twin of format, a plain surface format, as WebGPU code gets it by adding "-srgb".
static uint8_t editor_srgb_format(uint8_t format)
{
    return format == RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM ? RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB : RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB;
}


// Set up the GPU, once the window is open, to draw in linear colour, through an sRGB view of the
// surface. Without a GPU there is nothing to show; the reason has already been reported.
static void editor_init(void *user)
{
    editor *ed = user;

    if (!rc_gfx_init()) {
        rc_app_quit(1);
        return;
    }

    uint8_t format = rc_gfx_surface_preferred_format();

    ed->view_format = editor_srgb_format(format);
    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {.format = format, .view_formats = {ed->view_format}});

    ed->arena = rc_arena_make_default();
    ed->frame_arena = rc_arena_make_default();
    ed->status = status_make(ed->view_format, &ed->arena, ed->frame_arena);
}


// Release what init made, except the GPU objects, which richc releases with the device.
static void editor_deinit(void *user)
{
    editor *ed = user;

    rc_arena_release(&ed->frame_arena);
    rc_arena_release(&ed->arena);
}


// Space swaps the clear colour, which the render that follows shows.
static void editor_key_down(void *user, rc_scancode scancode, rc_key key, uint8_t modifiers)
{
    editor *ed = user;

    (void)key;
    (void)modifiers;
    if (scancode == RC_SCANCODE_SPACE) {
        ed->alt_colour = !ed->alt_colour;
    }
}


// Nothing moves on its own, so sleep until the next event.
static rc_app_next editor_update(void *user, uint64_t elapsed)
{
    (void)user;
    (void)elapsed;
    return RC_APP_NEXT_EVENT;
}


// Draw the window, size pixels.
static void editor_draw(editor *ed, rc_vec2i size)
{
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{
            .view = rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), &(rc_gfx_texture_view_desc) {.format = ed->view_format}),
            .load_op = RC_GFX_LOAD_OP_CLEAR,
            .clear_value = editor_clear_colour(ed)
        }}
    });

    status_draw(&ed->status, pass, size, ed->render_time, ed->frame_arena);
    rc_gfx_render_pass_end(pass);
    rc_gfx_queue_submit(rc_gfx_command_encoder_finish(encoder));
}


// Draw the window, and time it, for the next frame to show. Frames come only after input, or when
// the window is shown or resized.
static void editor_render(void *user, rc_vec2i size, float fraction)
{
    editor *ed = user;
    uint64_t start = rc_time_now_ns();

    (void)fraction;
    editor_draw(ed, size);

    uint64_t elapsed = rc_time_now_ns() - start;

    // A browser's clock can be too coarse to see a frame pass, but 0 would say that none had
    ed->render_time = elapsed > 0 ? elapsed : 1;
}


int32_t editor_run(void)
{
    return rc_app_run(&(rc_app_desc) {
        .title = RC_STR("Lowpoly"),
        .size = {.x = 1280, .y = 720},
        .user = &the_editor,
        .init = editor_init,
        .update = editor_update,
        .render = editor_render,
        .deinit = editor_deinit,
        .key_down = editor_key_down
    });
}


#ifdef LOWPOLY_TESTS

#include "richc/test.h"


RC_TEST(editor, space_toggles_colour)
{
    editor ed = {0};
    rc_gfx_color first = editor_clear_colour(&ed);

    editor_key_down(&ed, RC_SCANCODE_SPACE, RC_KEY_SPACE, 0);
    RC_CHECK(editor_clear_colour(&ed).b, !=, first.b);
    editor_key_down(&ed, RC_SCANCODE_SPACE, RC_KEY_SPACE, 0);
    RC_CHECK(editor_clear_colour(&ed).b, ==, first.b);
}


RC_TEST(editor, other_keys_leave_colour)
{
    editor ed = {0};

    editor_key_down(&ed, RC_SCANCODE_A, (rc_key)'a', 0);
    RC_CHECK_FALSE(ed.alt_colour);
}

#endif
