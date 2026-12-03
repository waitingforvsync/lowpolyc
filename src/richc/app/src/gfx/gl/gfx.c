// gfx.c
//
// The OpenGL ES 3.0 backend behind gfx.h.
//
// There is one device, and a GL context belongs to one thread anyway, so the backend's state is
// file-static. Every object lives in a genpool, and its handle indexes the pool. The pools live in
// the backend's arena, and go with it at rc_gfx_deinit.
//
// Encoders record commands rather than calling GL, and submit replays them, so work reaches GL in
// the order WebGPU would run it. A submitted command array is kept for the next encoder to
// reuse, so steady frames allocate nothing.
//
// So far the only texture is the surface's, which is the window's own framebuffer. It will become
// a texture of its own, copied to the window flipped at present (PLAN.md, "Y down on GL").

#include "richc/gfx/gfx.h"

#include "gfx/gl/gl.h"
#include "gfx/present.h"
#include "richc/arena.h"
#include "richc/mstr.h"
#include "richc/print.h"

// ---- commands ----

typedef enum rc_gl_command_type {
    RC_GL_COMMAND_TYPE_NONE = 0,
    RC_GL_COMMAND_TYPE_BEGIN_RENDER_PASS,
    RC_GL_COMMAND_TYPE_END_RENDER_PASS
} rc_gl_command_type;

// One recorded command, for submit to replay.
typedef struct rc_gl_command {
    uint32_t type;  // rc_gl_command_type
    union {
        rc_gfx_render_pass_desc begin_render_pass;
    };
} rc_gl_command;

#define RC_ARRAY_TYPE rc_gl_command
#define RC_ARRAY_NAME gl_command
#include "richc/array.template.h"

#define RC_ARRAY_TYPE rc_array_gl_command
#define RC_ARRAY_NAME gl_command_list
#include "richc/array.template.h"

// ---- objects ----

// A texture. So far the only one is the surface's.
typedef struct rc_gl_texture {
    uint32_t mip_level_count;
    uint8_t format;  // rc_gfx_texture_format
} rc_gl_texture;

// A command encoder, and whether it is recording a render pass.
typedef struct rc_gl_encoder {
    rc_array_gl_command commands;
    bool in_render_pass;
} rc_gl_encoder;

// A finished encoder's commands, waiting to be submitted.
typedef struct rc_gl_command_buffer {
    rc_array_gl_command commands;
} rc_gl_command_buffer;

#define RC_GENPOOL_TYPE rc_gl_texture
#define RC_GENPOOL_NAME gl_texture
#define RC_GENPOOL_HANDLE rc_gfx_texture
#include "richc/genpool.template.h"

#define RC_GENPOOL_TYPE rc_gl_encoder
#define RC_GENPOOL_NAME gl_encoder
#define RC_GENPOOL_HANDLE rc_gfx_command_encoder
#include "richc/genpool.template.h"

#define RC_GENPOOL_TYPE rc_gl_command_buffer
#define RC_GENPOOL_NAME gl_command_buffer
#define RC_GENPOOL_HANDLE rc_gfx_command_buffer
#include "richc/genpool.template.h"

// ---- the backend ----

// Everything the backend holds for the device. {0} is no device.
typedef struct rc_gl_backend {
    bool initialised;

    rc_gl_context context;
    rc_gl_window window;
    rc_arena arena;

    rc_genpool_gl_texture textures;
    rc_genpool_gl_encoder encoders;
    rc_genpool_gl_command_buffer command_buffers;

    // Emptied command arrays, for the next encoders
    rc_array_gl_command_list spare_commands;

    // rc_gfx_texture_format: the surface's, once configured
    uint8_t surface_format;

    // This frame's surface texture, or none until render takes it
    rc_gfx_texture surface_texture;

    // Whether the surface holds anything drawn this frame. Until it does, it holds zeros, as a
    // canvas's new texture does.
    bool surface_drawn;
} rc_gl_backend;

static rc_gl_backend the_backend;

#ifndef NDEBUG
// Report every GL error raised since the last check, as from where.
static void rc_gl_report_errors(rc_str where)
{
    for (GLenum error = rc_glGetError(); error != GL_NO_ERROR; error = rc_glGetError()) {
        rc_arena scratch = the_backend.arena;
        rc_mstr message = rc_mstr_from_str(where, 64, &scratch);

        rc_mstr_append(&message, RC_STR(": GL error 0x"), &scratch);
        rc_mstr_append_hex16(&message, (uint16_t)error, &scratch);
        rc_mstr_append_char(&message, '\n', &scratch);
        rc_print_err(message.view);
    }
}
#endif


// ---- the device ----

// Report that GL has no function called name.
static void rc_gl_report_missing(const char *name)
{
    rc_arena scratch = rc_arena_make_default();
    rc_mstr message = rc_mstr_from_str(RC_STR("rc_gfx_init: GL has no "), 64, &scratch);

    rc_mstr_append(&message, rc_str_from_cstr(name), &scratch);
    rc_mstr_append_char(&message, '\n', &scratch);
    rc_print_err(message.view);
    rc_arena_release(&scratch);
}


// Look up every GL function in context. False, once the first one missing is reported, if any are.
static bool rc_gl_load_all(const rc_gl_context *context)
{
    const char *missing = rc_gl_load(context);

    if (missing) {
        rc_gl_report_missing(missing);
    }

    return !missing;
}


// The device, on context and the window: everything else starts empty.
static void rc_gl_backend_start(rc_gl_context context, rc_gl_window window)
{
    the_backend = (rc_gl_backend) {
        .initialised = true,
        .context = context,
        .window = window,
        .arena = rc_arena_make_default()
    };
}


// Start the device on context, drawing to the window, if context has every GL function we use and
// the window can be drawn to. Otherwise release context and return false; the reason is reported.
static bool rc_gl_backend_start_on(rc_gl_context context)
{
    if (!rc_gl_load_all(&context)) {
        rc_gl_context_release(&context);
        return false;
    }

    rc_gl_window window = rc_gl_window_make(&context);

    if (!window.surface_) {
        rc_gl_context_release(&context);
        return false;
    }

    rc_gl_backend_start(context, window);
    return true;
}


bool rc_gfx_init(void)
{
    RC_ASSERT(!the_backend.initialised);

    rc_gl_context context = rc_gl_context_make();

    // rc_gl_context_make reports its own failures
    if (!context.context_) {
        return false;
    }

    return rc_gl_backend_start_on(context);
}


void rc_gfx_deinit(void)
{
    rc_gl_backend *b = &the_backend;

    if (!b->initialised) {
        return;
    }

    // The pools and command arrays all live in the arena
    rc_gl_window_release(&b->window, &b->context);
    rc_gl_context_release(&b->context);
    rc_arena_release(&b->arena);
    *b = (rc_gl_backend) {0};
}


// ---- the surface ----

uint8_t rc_gfx_surface_preferred_format(void)
{
    RC_ASSERT(the_backend.initialised);
    return RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM;
}


void rc_gfx_surface_configure(const rc_gfx_surface_desc *desc)
{
    RC_ASSERT(the_backend.initialised);
    RC_ASSERT(desc);

    // The window's framebuffer has only the one format
    RC_ASSERT(desc->format == RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    the_backend.surface_format = desc->format;
}


rc_gfx_texture rc_gfx_surface_current_texture(void)
{
    rc_gl_backend *b = &the_backend;

    RC_ASSERT(b->surface_format != RC_GFX_TEXTURE_FORMAT_NONE);
    if (rc_gfx_texture_is_none(b->surface_texture)) {
        rc_gl_texture texture = {.mip_level_count = 1, .format = b->surface_format};

        b->surface_texture = rc_genpool_gl_texture_add(&b->textures, texture, &b->arena);
    }

    return b->surface_texture;
}


// Clear the window's framebuffer to colour, unlimited by the scissor or the colour mask, as
// WebGPU's clears are.
static void rc_gl_clear_surface(rc_gfx_color colour)
{
    GLfloat value[4] = {colour.r, colour.g, colour.b, colour.a};

    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    rc_glDisable(GL_SCISSOR_TEST);
    rc_glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    rc_glClearBufferfv(GL_COLOR, 0, value);
}


bool rc_gfx_present(void)
{
    rc_gl_backend *b = &the_backend;

    if (!b->initialised || rc_gfx_texture_is_none(b->surface_texture)) {
        return false;
    }

    // Taken but never drawn to, the texture is still all zeros
    if (!b->surface_drawn) {
        rc_gl_clear_surface((rc_gfx_color) {0});
    }

    rc_gl_window_present(b->window, &b->context);

    // The next frame's texture is new, with a new handle, so views of this one are caught
    rc_genpool_gl_texture_remove(&b->textures, b->surface_texture);
    b->surface_texture = (rc_gfx_texture) {0};
    b->surface_drawn = false;
    return true;
}


// ---- textures ----

rc_gfx_texture_view rc_gfx_texture_view_make(rc_gfx_texture texture, const rc_gfx_texture_view_desc *desc)
{
    rc_gl_texture t = rc_genpool_gl_texture_get(&the_backend.textures, texture);
    rc_gfx_texture_view_desc whole = {0};
    const rc_gfx_texture_view_desc *d = desc ? desc : &whole;

    RC_ASSERT(d->base_mip_level < t.mip_level_count);

    uint32_t rest = t.mip_level_count - d->base_mip_level;
    uint32_t count = d->mip_level_count ? d->mip_level_count : rest;

    RC_ASSERT(count <= rest);
    return (rc_gfx_texture_view) {.texture = texture, .base_mip_level = d->base_mip_level, .mip_level_count = count};
}


// ---- recording ----

// An emptied command array to record into, or a new one if none are spare.
static rc_array_gl_command rc_gl_take_spare_commands(void)
{
    if (rc_array_gl_command_list_is_empty(&the_backend.spare_commands)) {
        return (rc_array_gl_command) {0};
    }

    return rc_array_gl_command_list_pop(&the_backend.spare_commands);
}


rc_gfx_command_encoder rc_gfx_command_encoder_make(void)
{
    rc_gl_backend *b = &the_backend;
    rc_gl_encoder encoder = {.commands = rc_gl_take_spare_commands()};

    RC_ASSERT(b->initialised);
    return rc_genpool_gl_encoder_add(&b->encoders, encoder, &b->arena);
}


// Record command on encoder e.
static void rc_gl_record(rc_gl_encoder *e, rc_gl_command command)
{
    rc_array_gl_command_push(&e->commands, command, &the_backend.arena);
}


// How many colour attachments desc has: those before the first with no view.
static uint32_t rc_gl_color_attachment_count(const rc_gfx_render_pass_desc *desc)
{
    uint32_t count = 0;

    while (count < RC_GFX_MAX_COLOR_ATTACHMENTS && !rc_gfx_texture_is_none(desc->color_attachments[count].view.texture)) {
        count++;
    }

    return count;
}


// True if a render pass can draw to view: one mip of a live texture. So far that is only this
// frame's surface texture.
static bool rc_gl_attachment_view_is_valid(rc_gfx_texture_view view)
{
    if (!rc_genpool_gl_texture_is_valid(&the_backend.textures, view.texture)) {
        return false;
    }

    return view.mip_level_count == 1 && rc_gfx_texture_is_equal(view.texture, the_backend.surface_texture);
}


// True if a render pass can draw to attachment, and its ops are ones we know.
static bool rc_gl_color_attachment_is_valid(const rc_gfx_color_attachment *attachment)
{
    if (attachment->load_op > RC_GFX_LOAD_OP_LOAD || attachment->store_op > RC_GFX_STORE_OP_DISCARD) {
        return false;
    }

    return rc_gl_attachment_view_is_valid(attachment->view);
}


// True if every colour attachment from first on has no view, so the list has no gaps.
static bool rc_gl_color_attachments_are_empty_from(const rc_gfx_render_pass_desc *desc, uint32_t first)
{
    for (uint32_t i = first; i < RC_GFX_MAX_COLOR_ATTACHMENTS; i++) {
        if (!rc_gfx_texture_is_none(desc->color_attachments[i].view.texture)) {
            return false;
        }
    }

    return true;
}


// True if a render pass can draw to desc's attachments. So far that is one colour attachment, the
// window's, and no depth attachment.
static bool rc_gl_render_pass_desc_is_valid(const rc_gfx_render_pass_desc *desc)
{
    if (!desc || rc_gl_color_attachment_count(desc) != 1) {
        return false;
    }

    if (!rc_gl_color_attachments_are_empty_from(desc, 1)) {
        return false;
    }

    if (!rc_gfx_texture_is_none(desc->depth_stencil_attachment.view.texture)) {
        return false;
    }

    return rc_gl_color_attachment_is_valid(&desc->color_attachments[0]);
}


rc_gfx_render_pass rc_gfx_command_encoder_begin_render_pass(rc_gfx_command_encoder encoder, const rc_gfx_render_pass_desc *desc)
{
    rc_gl_backend *b = &the_backend;
    rc_gl_encoder *e = rc_genpool_gl_encoder_at(&b->encoders, encoder);

    RC_ASSERT(!e->in_render_pass);
    RC_ASSERT(rc_gl_render_pass_desc_is_valid(desc));
    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_BEGIN_RENDER_PASS, .begin_render_pass = *desc});
    e->in_render_pass = true;

    // A render pass is its encoder, seen through another type
    return (rc_gfx_render_pass) {.index_ = encoder.index_, .gen_ = encoder.gen_};
}


void rc_gfx_render_pass_end(rc_gfx_render_pass pass)
{
    rc_gl_backend *b = &the_backend;
    rc_gfx_command_encoder encoder = {.index_ = pass.index_, .gen_ = pass.gen_};
    rc_gl_encoder *e = rc_genpool_gl_encoder_at(&b->encoders, encoder);

    RC_ASSERT(e->in_render_pass);
    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_END_RENDER_PASS});
    e->in_render_pass = false;
}


rc_gfx_command_buffer rc_gfx_command_encoder_finish(rc_gfx_command_encoder encoder)
{
    rc_gl_backend *b = &the_backend;
    rc_gl_encoder e = rc_genpool_gl_encoder_get(&b->encoders, encoder);

    RC_ASSERT(!e.in_render_pass);
    rc_genpool_gl_encoder_remove(&b->encoders, encoder);
    return rc_genpool_gl_command_buffer_add(&b->command_buffers, (rc_gl_command_buffer) {.commands = e.commands}, &b->arena);
}


// ---- replay ----

// Start a render pass on the window's framebuffer: clear its attachment, or keep what it holds,
// which is zeros if nothing has drawn to it this frame.
static void rc_gl_begin_render_pass(const rc_gfx_render_pass_desc *desc)
{
    const rc_gfx_color_attachment *attachment = &desc->color_attachments[0];

    // A texture released, or a surface texture presented, since the pass was recorded
    RC_ASSERT(rc_gl_render_pass_desc_is_valid(desc));
    if (attachment->load_op != RC_GFX_LOAD_OP_LOAD) {
        rc_gl_clear_surface(attachment->clear_value);
    }
    else if (!the_backend.surface_drawn) {
        rc_gl_clear_surface((rc_gfx_color) {0});
    }
    else {
        rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    }

    the_backend.surface_drawn = true;
}


// End a render pass: let GL drop the attachment if it need not keep it, after which it reads as
// zeros again.
static void rc_gl_end_render_pass(const rc_gfx_render_pass_desc *desc)
{
    if (desc->color_attachments[0].store_op == RC_GFX_STORE_OP_DISCARD) {
        // The window's framebuffer names its colour buffer GL_COLOR
        GLenum attachment = GL_COLOR;

        rc_glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &attachment);
        the_backend.surface_drawn = false;
    }
}


// Make the GL calls the commands stand for.
static void rc_gl_replay(rc_view_gl_command commands)
{
    const rc_gfx_render_pass_desc *pass = NULL;

    for (uint32_t i = 0; i < commands.num; i++) {
        const rc_gl_command *command = rc_view_gl_command_at(commands, i);

        switch ((rc_gl_command_type)command->type) {
            case RC_GL_COMMAND_TYPE_BEGIN_RENDER_PASS:
                pass = &command->begin_render_pass;
                rc_gl_begin_render_pass(pass);
                break;

            case RC_GL_COMMAND_TYPE_END_RENDER_PASS:
                RC_ASSERT(pass);
                rc_gl_end_render_pass(pass);
                pass = NULL;
                break;

            default:
                RC_UNREACHABLE();
        }
    }
}


void rc_gfx_queue_submit(rc_gfx_command_buffer commands)
{
    rc_gl_backend *b = &the_backend;
    rc_array_gl_command recorded = rc_genpool_gl_command_buffer_get(&b->command_buffers, commands).commands;

    rc_genpool_gl_command_buffer_remove(&b->command_buffers, commands);
    rc_gl_replay(recorded.view);

    // Asking GL for errors can stall it, so only debug builds do
#ifndef NDEBUG
    rc_gl_report_errors(RC_STR("rc_gfx_queue_submit"));
#endif

    // Keep the array for the next encoder
    rc_array_gl_command_reset(&recorded);
    rc_array_gl_command_list_push(&b->spare_commands, recorded, &b->arena);
}
