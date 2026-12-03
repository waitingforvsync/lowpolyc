// editor.c
//
// The mesh editor's top level. For now it clears the window to one of two colours, and space
// swaps between them.

#include "editor.h"

#include "richc/app/app.h"
#include "richc/gfx/gfx.h"

// The editor's state: which colour it clears to.
typedef struct editor {
    bool alt_colour;
} editor;

// On wasm, rc_app_run returns before the first render, so the state cannot live on the stack.
static editor the_editor;

// The colour to clear the window to.
static rc_gfx_color editor_clear_colour(const editor *ed)
{
    if (ed->alt_colour) {
        return (rc_gfx_color) {.r = 0.10f, .g = 0.20f, .b = 0.45f, .a = 1.0f};
    }

    return (rc_gfx_color) {.r = 0.12f, .g = 0.12f, .b = 0.12f, .a = 1.0f};
}


// Set up the GPU, once the window is open. Without one there is nothing to show; the reason has
// already been reported.
static void editor_init(void *user)
{
    (void)user;

    if (!rc_gfx_init()) {
        rc_app_quit(1);
        return;
    }

    rc_gfx_surface_configure(&(rc_gfx_surface_desc) {.format = rc_gfx_surface_preferred_format()});
}


// Space swaps the clear colour, which the render that follows shows.
static void editor_event(void *user, const rc_app_event *event)
{
    editor *ed = user;

    if (event->type == RC_APP_EVENT_TYPE_KEY_DOWN && event->scancode == RC_SCANCODE_SPACE) {
        ed->alt_colour = !ed->alt_colour;
    }
}


// Nothing moves on its own, so sleep until the next event.
static uint64_t editor_update(void *user, uint64_t elapsed)
{
    (void)user;
    (void)elapsed;
    return RC_APP_UNTIL_EVENT;
}


// Clear the window. It is drawn only after an event, or when it is shown or resized.
static void editor_render(void *user, float fraction)
{
    const editor *ed = user;
    rc_gfx_command_encoder encoder = rc_gfx_command_encoder_make();
    rc_gfx_render_pass pass = rc_gfx_command_encoder_begin_render_pass(encoder, &(rc_gfx_render_pass_desc) {
        .color_attachments = {{
            .view = rc_gfx_texture_view_make(rc_gfx_surface_current_texture(), NULL),
            .load_op = RC_GFX_LOAD_OP_CLEAR,
            .clear_value = editor_clear_colour(ed)
        }}
    });

    (void)fraction;
    rc_gfx_render_pass_end(pass);
    rc_gfx_queue_submit(rc_gfx_command_encoder_finish(encoder));
}


int32_t editor_run(void)
{
    return rc_app_run(&(rc_app_desc) {
        .title = RC_STR("Lowpoly"),
        .width = 1280,
        .height = 720,
        .user = &the_editor,
        .init = editor_init,
        .event = editor_event,
        .update = editor_update,
        .render = editor_render
    });
}


#ifdef LOWPOLY_TESTS

#include "richc/test.h"


RC_TEST(editor, space_toggles_colour)
{
    editor ed = {0};
    rc_app_event space = {.type = RC_APP_EVENT_TYPE_KEY_DOWN, .scancode = RC_SCANCODE_SPACE};
    rc_gfx_color first = editor_clear_colour(&ed);

    editor_event(&ed, &space);
    RC_CHECK(editor_clear_colour(&ed).b, !=, first.b);
    editor_event(&ed, &space);
    RC_CHECK(editor_clear_colour(&ed).b, ==, first.b);
}


RC_TEST(editor, other_events_leave_colour)
{
    editor ed = {0};
    rc_app_event release = {.type = RC_APP_EVENT_TYPE_KEY_UP, .scancode = RC_SCANCODE_SPACE};
    rc_app_event other = {.type = RC_APP_EVENT_TYPE_KEY_DOWN, .scancode = RC_SCANCODE_NONE};

    editor_event(&ed, &release);
    editor_event(&ed, &other);
    RC_CHECK_FALSE(ed.alt_colour);
}

#endif
