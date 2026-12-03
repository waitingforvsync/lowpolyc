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
// WebGPU's framebuffer has row 0 at the top, and GL's at the bottom. The GLSL ES vertex shaders
// flip y, and pipelines reverse the front face to match, so what is drawn lies in memory as WebGPU
// would lay it out. The surface's texture is a GL texture of its own, which would show upside down
// in the window, so presenting copies it there flipped (PLAN.md, "Y down on GL").

#include "richc/gfx/gfx.h"

#include "gfx/gl/gl.h"
#include "gfx/present.h"
#include "richc/app/app.h"
#include "richc/arena.h"
#include "richc/mstr.h"
#include "richc/print.h"

// ---- commands ----

typedef enum rc_gl_command_type {
    RC_GL_COMMAND_TYPE_NONE = 0,
    RC_GL_COMMAND_TYPE_BEGIN_RENDER_PASS,
    RC_GL_COMMAND_TYPE_SET_PIPELINE,
    RC_GL_COMMAND_TYPE_DRAW,
    RC_GL_COMMAND_TYPE_END_RENDER_PASS
} rc_gl_command_type;

// A draw's counts, as GL takes them.
typedef struct rc_gl_draw {
    GLsizei vertex_count;
    GLsizei instance_count;
    GLint first_vertex;
} rc_gl_draw;

// One recorded command, for submit to replay.
typedef struct rc_gl_command {
    uint8_t type;  // rc_gl_command_type
    union {
        rc_gfx_render_pass_desc begin_render_pass;
        rc_gfx_render_pipeline set_pipeline;
        rc_gl_draw draw;
    };
} rc_gl_command;

#define RC_ARRAY_TYPE rc_gl_command
#define RC_ARRAY_NAME gl_command
#include "richc/array.template.h"

#define RC_ARRAY_TYPE rc_array_gl_command
#define RC_ARRAY_NAME gl_command_list
#include "richc/array.template.h"

// ---- objects ----

// A texture: what a view or an attachment needs to know of it. So far the only one is the
// surface's, whose GL texture the surface holds.
typedef struct rc_gl_texture {
    rc_vec2i size;
    uint32_t mip_level_count;
    uint8_t format;  // rc_gfx_texture_format
} rc_gl_texture;

// A shader module: the package it was made from, which outlives it.
typedef struct rc_gl_shader_module {
    const rc_shader_package *package;
} rc_gl_shader_module;

// The formats of a pipeline's colour targets, or of a render pass's colour attachments, in order.
typedef struct rc_gl_formats {
    uint8_t formats[RC_GFX_MAX_COLOR_ATTACHMENTS];  // rc_gfx_texture_format; NONE past the last
} rc_gl_formats;

// A render pipeline: its GL program and vertex array, the state a draw sets, and the formats of
// the colour targets it draws to.
typedef struct rc_gl_pipeline {
    GLuint program;
    GLuint vertex_array;
    GLenum mode;
    GLenum front_face;
    GLenum cull_face;  // 0 to cull nothing
    rc_gl_formats targets;
} rc_gl_pipeline;

// A command encoder: what it has recorded, and while it records a render pass, the formats of the
// pass's colour attachments and the pipeline set, if any, for draws to check.
typedef struct rc_gl_encoder {
    rc_array_gl_command commands;
    rc_gfx_render_pipeline pipeline;
    rc_gl_formats attachments;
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

#define RC_GENPOOL_TYPE rc_gl_shader_module
#define RC_GENPOOL_NAME gl_shader_module
#define RC_GENPOOL_HANDLE rc_gfx_shader_module
#include "richc/genpool.template.h"

#define RC_GENPOOL_TYPE rc_gl_pipeline
#define RC_GENPOOL_NAME gl_pipeline
#define RC_GENPOOL_HANDLE rc_gfx_render_pipeline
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

// The surface: its format once configured, and the GL texture and framebuffer that hold each
// frame's texture, kept from frame to frame and remade when the window's size changes.
typedef struct rc_gl_surface {
    GLuint texture;
    GLuint framebuffer;
    rc_vec2i size;
    uint8_t format;  // rc_gfx_texture_format

    // This frame's texture, or none until render takes it
    rc_gfx_texture current;

    // Whether the texture holds anything drawn this frame. Until it does, it holds zeros, as a
    // canvas's new texture does.
    bool drawn;
} rc_gl_surface;

// Everything the backend holds for the device. {0} is no device.
typedef struct rc_gl_backend {
    bool initialised;

    rc_gl_context context;
    rc_gl_window window;
    rc_arena arena;

    rc_genpool_gl_texture textures;
    rc_genpool_gl_shader_module shader_modules;
    rc_genpool_gl_pipeline pipelines;
    rc_genpool_gl_encoder encoders;
    rc_genpool_gl_command_buffer command_buffers;

    // Emptied command arrays, for the next encoders
    rc_array_gl_command_list spare_commands;

    rc_gl_surface surface;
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


// The device, on context and the window: everything else starts empty. GL dithers colour by
// default, which WebGPU never does, so it is turned off for good.
static void rc_gl_backend_start(rc_gl_context context, rc_gl_window window)
{
    rc_glDisable(GL_DITHER);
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

    // The context takes its GL objects with it (on wasm the page keeps it, and them), and the arena
    // takes the pools and command arrays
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

    // The texture is copied to the window, so it must have a format that copies to the window's
    RC_ASSERT(desc->format == RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    the_backend.surface.format = desc->format;
}


// Make the surface's GL texture size pixels in size, in place of any it had, and attach it to the
// surface's framebuffer, made the first time.
static void rc_gl_resize_surface(rc_gl_surface *s, rc_vec2i size)
{
    if (s->texture) {
        rc_glDeleteTextures(1, &s->texture);
    }

    if (!s->framebuffer) {
        rc_glGenFramebuffers(1, &s->framebuffer);
    }

    rc_glGenTextures(1, &s->texture);
    rc_glBindTexture(GL_TEXTURE_2D, s->texture);
    rc_glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, size.x, size.y);
    rc_glBindTexture(GL_TEXTURE_2D, 0);
    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s->framebuffer);
    rc_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->texture, 0);
    RC_ASSERT(rc_glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    s->size = size;
}


rc_gfx_texture rc_gfx_surface_current_texture(void)
{
    rc_gl_backend *b = &the_backend;
    rc_gl_surface *s = &b->surface;

    RC_ASSERT(s->format != RC_GFX_TEXTURE_FORMAT_NONE);
    if (rc_gfx_texture_is_none(s->current)) {
        // A window with no area still has a texture, of one pixel
        rc_vec2i size = rc_vec2i_component_max(rc_app_size(), rc_vec2i_make(1, 1));

        if (!rc_vec2i_is_equal(size, s->size)) {
            rc_gl_resize_surface(s, size);
        }

        rc_gl_texture texture = {.size = size, .mip_level_count = 1, .format = s->format};

        s->current = rc_genpool_gl_texture_add(&b->textures, texture, &b->arena);
    }

    return s->current;
}


// Clear the colour buffer of the framebuffer bound for drawing to colour, unlimited by the scissor
// or the colour mask, as WebGPU's clears are.
static void rc_gl_clear_color(rc_gfx_color colour)
{
    GLfloat value[4] = {colour.r, colour.g, colour.b, colour.a};

    rc_glDisable(GL_SCISSOR_TEST);
    rc_glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    rc_glClearBufferfv(GL_COLOR, 0, value);
}


// Copy the surface's texture to the window, flipped so row 0 is at the top, then let GL drop the
// texture's contents, which the next frame does not see.
static void rc_gl_copy_surface_to_window(const rc_gl_surface *s)
{
    GLenum attachment = GL_COLOR_ATTACHMENT0;

    rc_glBindFramebuffer(GL_READ_FRAMEBUFFER, s->framebuffer);
    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    rc_glDisable(GL_SCISSOR_TEST);
    rc_glBlitFramebuffer(0, 0, s->size.x, s->size.y, 0, s->size.y, s->size.x, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    rc_glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 1, &attachment);
}


bool rc_gfx_present(void)
{
    rc_gl_backend *b = &the_backend;
    rc_gl_surface *s = &b->surface;

    if (!b->initialised || rc_gfx_texture_is_none(s->current)) {
        return false;
    }

    // Taken but never drawn to, the texture is still all zeros, so the window can be cleared
    // instead of copied to
    if (s->drawn) {
        rc_gl_copy_surface_to_window(s);
    }
    else {
        rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        rc_gl_clear_color((rc_gfx_color) {0});
    }

    rc_gl_window_present(b->window, &b->context);

    // The next frame's texture is new, with a new handle, so views of this one are caught
    rc_genpool_gl_texture_remove(&b->textures, s->current);
    s->current = (rc_gfx_texture) {0};
    s->drawn = false;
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


// ---- shader modules ----

rc_gfx_shader_module rc_gfx_shader_module_make(const rc_gfx_shader_module_desc *desc)
{
    rc_gl_backend *b = &the_backend;

    RC_ASSERT(b->initialised);
    RC_ASSERT(desc && desc->package);

    // Every program we compile is GLSL ES 3.00, so the package must have it
    RC_ASSERT(desc->package->targets & RC_SHADER_TARGET_BIT(GLSL_ES300));
    return rc_genpool_gl_shader_module_add(&b->shader_modules, (rc_gl_shader_module) {.package = desc->package}, &b->arena);
}


void rc_gfx_shader_module_release(rc_gfx_shader_module module)
{
    rc_genpool_gl_shader_module_remove(&the_backend.shader_modules, module);
}


// ---- render pipelines ----

// The index of package's only entry point for stage, or RC_INDEX_NONE if it has none or several.
static uint32_t rc_gl_only_entry_point(const rc_shader_package *package, rc_shader_stage stage)
{
    uint32_t found = RC_INDEX_NONE;

    for (uint32_t i = 0; i < package->entry_points.num; i++) {
        if (rc_view_shader_entry_point_get(package->entry_points, i).stage != stage) {
            continue;
        }

        if (found != RC_INDEX_NONE) {
            return RC_INDEX_NONE;
        }

        found = i;
    }

    return found;
}


// The entry point for stage that a pipeline names: the one called name in module's package, or
// with name empty, its only one for stage.
static rc_shader_entry_point rc_gl_entry_point(rc_gfx_shader_module module, rc_str name, rc_shader_stage stage)
{
    const rc_shader_package *package = rc_genpool_gl_shader_module_get(&the_backend.shader_modules, module).package;
    uint32_t index = rc_str_is_empty(name) ? rc_gl_only_entry_point(package, stage) : rc_shader_package_find(*package, name);

    RC_ASSERT(index != RC_INDEX_NONE);

    rc_shader_entry_point entry = rc_view_shader_entry_point_get(package->entry_points, index);

    RC_ASSERT(entry.stage == stage);
    return entry;
}


// Print what GL says went wrong in making a shader or program, as log_length bytes from get_log.
static void rc_gl_report_log(rc_str what, GLint log_length, void (*get_log)(GLuint, GLsizei, GLsizei *, GLchar *), GLuint name)
{
    rc_arena scratch = the_backend.arena;
    uint32_t capacity = log_length > 0 ? (uint32_t)log_length : 1;
    GLchar *log = rc_arena_alloc(&scratch, capacity);
    GLsizei length = 0;
    rc_mstr message = rc_mstr_from_str(what, 64, &scratch);

    log[0] = 0;
    get_log(name, (GLsizei)capacity, &length, log);
    rc_mstr_append(&message, RC_STR(" failed:\n"), &scratch);
    rc_mstr_append(&message, rc_str_from_ptr(log, (uint32_t)length), &scratch);
    rc_mstr_append_char(&message, '\n', &scratch);
    rc_print_err(message.view);
}


// A compiled GL shader of type from entry's GLSL ES 3.00 program. The GLSL comes from our own
// translator, so a failure is a bug: it is reported, and asserts.
static GLuint rc_gl_compile(rc_shader_entry_point entry, GLenum type)
{
    rc_shader_program program = rc_shader_entry_point_program(entry, RC_SHADER_TARGET_GLSL_ES300);
    const GLchar *code = (const GLchar *)program.code.data;
    GLint length = (GLint)program.code.num;
    GLuint shader = rc_glCreateShader(type);
    GLint compiled = GL_FALSE;

    rc_glShaderSource(shader, 1, &code, &length);
    rc_glCompileShader(shader);
    rc_glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        GLint log_length = 0;

        rc_glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &log_length);
        rc_gl_report_log(RC_STR("rc_gfx_render_pipeline_make: compiling"), log_length, rc_glGetShaderInfoLog, shader);
    }

    RC_ASSERT(compiled);
    return shader;
}


// A GL program linked from the vertex and fragment entry points. As with compiling, a failure is
// reported and asserts.
static GLuint rc_gl_link(rc_shader_entry_point vertex, rc_shader_entry_point fragment)
{
    GLuint vertex_shader = rc_gl_compile(vertex, GL_VERTEX_SHADER);
    GLuint fragment_shader = rc_gl_compile(fragment, GL_FRAGMENT_SHADER);
    GLuint program = rc_glCreateProgram();
    GLint linked = GL_FALSE;

    rc_glAttachShader(program, vertex_shader);
    rc_glAttachShader(program, fragment_shader);
    rc_glLinkProgram(program);
    rc_glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        GLint log_length = 0;

        rc_glGetProgramiv(program, GL_INFO_LOG_LENGTH, &log_length);
        rc_gl_report_log(RC_STR("rc_gfx_render_pipeline_make: linking"), log_length, rc_glGetProgramInfoLog, program);
    }

    RC_ASSERT(linked);

    // The program keeps what it needs of them
    rc_glDetachShader(program, vertex_shader);
    rc_glDetachShader(program, fragment_shader);
    rc_glDeleteShader(vertex_shader);
    rc_glDeleteShader(fragment_shader);
    return program;
}


// The GL draw mode for an rc_gfx_primitive_topology.
static GLenum rc_gl_mode(uint8_t topology)
{
    switch ((rc_gfx_primitive_topology)topology) {
        case RC_GFX_PRIMITIVE_TOPOLOGY_POINT_LIST:
            return GL_POINTS;
        case RC_GFX_PRIMITIVE_TOPOLOGY_LINE_LIST:
            return GL_LINES;
        case RC_GFX_PRIMITIVE_TOPOLOGY_LINE_STRIP:
            return GL_LINE_STRIP;
        case RC_GFX_PRIMITIVE_TOPOLOGY_NONE:
        case RC_GFX_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
            return GL_TRIANGLES;
        case RC_GFX_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP:
            return GL_TRIANGLE_STRIP;
        default:
            RC_UNREACHABLE();
    }
}


// GL's front face for an rc_gfx_front_face. The vertex shaders flip y, which turns each triangle's
// winding over, so GL's is the other way round.
static GLenum rc_gl_front_face(uint8_t front_face)
{
    switch ((rc_gfx_front_face)front_face) {
        case RC_GFX_FRONT_FACE_NONE:
        case RC_GFX_FRONT_FACE_CCW:
            return GL_CW;
        case RC_GFX_FRONT_FACE_CW:
            return GL_CCW;
        default:
            RC_UNREACHABLE();
    }
}


// GL's face to cull for an rc_gfx_cull_mode, or 0 to cull none.
static GLenum rc_gl_cull_face(uint8_t cull_mode)
{
    switch ((rc_gfx_cull_mode)cull_mode) {
        case RC_GFX_CULL_MODE_NONE:
            return 0;
        case RC_GFX_CULL_MODE_FRONT:
            return GL_FRONT;
        case RC_GFX_CULL_MODE_BACK:
            return GL_BACK;
        default:
            RC_UNREACHABLE();
    }
}


// True if fragment writes a float colour at location, as a target of a UNORM format needs.
static bool rc_gl_has_float_output(rc_shader_entry_point fragment, uint32_t location)
{
    for (uint32_t i = 0; i < fragment.outputs.num; i++) {
        rc_shader_location output = rc_view_shader_location_get(fragment.outputs, i);

        if (output.location == location) {
            return output.format >= RC_SHADER_FORMAT_FLOAT32 && output.format <= RC_SHADER_FORMAT_FLOAT32X4;
        }
    }

    return false;
}


// The formats of desc's colour targets, checking that the list has no gaps, that each is one we can
// draw to, and that fragment writes a colour of the right type for each.
static rc_gl_formats rc_gl_target_formats(const rc_gfx_fragment_state *desc, rc_shader_entry_point fragment)
{
    rc_gl_formats targets = {0};
    bool ended = false;

    for (uint32_t i = 0; i < RC_GFX_MAX_COLOR_ATTACHMENTS; i++) {
        uint8_t format = desc->targets[i].format;

        ended = ended || format == RC_GFX_TEXTURE_FORMAT_NONE;
        RC_ASSERT(!ended || format == RC_GFX_TEXTURE_FORMAT_NONE);
        RC_ASSERT(ended || (format == RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM && rc_gl_has_float_output(fragment, i)));
        targets.formats[i] = format;
    }

    return targets;
}


// A new, empty GL vertex array.
static GLuint rc_gl_make_vertex_array(void)
{
    GLuint vertex_array = 0;

    rc_glGenVertexArrays(1, &vertex_array);
    return vertex_array;
}


// True if entry's GLSL ES program binds nothing.
static bool rc_gl_binds_nothing(rc_shader_entry_point entry)
{
    return rc_shader_entry_point_program(entry, RC_SHADER_TARGET_GLSL_ES300).slots.num == 0;
}


// True if no vertex buffer in desc has an attribute.
static bool rc_gl_has_no_vertex_buffers(const rc_gfx_vertex_state *desc)
{
    for (uint32_t i = 0; i < RC_GFX_MAX_VERTEX_BUFFERS; i++) {
        if (desc->buffers[i].attributes[0].format != RC_GFX_VERTEX_FORMAT_NONE) {
            return false;
        }
    }

    return true;
}


rc_gfx_render_pipeline rc_gfx_render_pipeline_make(const rc_gfx_render_pipeline_desc *desc)
{
    rc_gl_backend *b = &the_backend;

    RC_ASSERT(b->initialised);
    RC_ASSERT(desc);

    rc_shader_entry_point vertex = rc_gl_entry_point(desc->vertex.module, desc->vertex.entry_point, RC_SHADER_STAGE_VERTEX);
    rc_shader_entry_point fragment = rc_gl_entry_point(desc->fragment.module, desc->fragment.entry_point, RC_SHADER_STAGE_FRAGMENT);

    // Not supported yet, so asserted: vertex buffers, depth and bind groups
    RC_ASSERT(rc_gl_has_no_vertex_buffers(&desc->vertex) && vertex.inputs.num == 0);
    RC_ASSERT(desc->depth_stencil.format == RC_GFX_TEXTURE_FORMAT_NONE);
    RC_ASSERT(rc_gl_binds_nothing(vertex) && rc_gl_binds_nothing(fragment));

    rc_gl_pipeline pipeline = {
        .program = rc_gl_link(vertex, fragment),
        .vertex_array = rc_gl_make_vertex_array(),
        .mode = rc_gl_mode(desc->primitive.topology),
        .front_face = rc_gl_front_face(desc->primitive.front_face),
        .cull_face = rc_gl_cull_face(desc->primitive.cull_mode),
        .targets = rc_gl_target_formats(&desc->fragment, fragment)
    };

    return rc_genpool_gl_pipeline_add(&b->pipelines, pipeline, &b->arena);
}


void rc_gfx_render_pipeline_release(rc_gfx_render_pipeline pipeline)
{
    rc_gl_backend *b = &the_backend;
    rc_gl_pipeline p = rc_genpool_gl_pipeline_get(&b->pipelines, pipeline);

    rc_glDeleteProgram(p.program);
    rc_glDeleteVertexArrays(1, &p.vertex_array);
    rc_genpool_gl_pipeline_remove(&b->pipelines, pipeline);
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


// The encoder recording pass, which must be recording one: a render pass is its encoder, seen
// through another type.
static rc_gl_encoder *rc_gl_pass_encoder(rc_gfx_render_pass pass)
{
    rc_gfx_command_encoder encoder = {.index_ = pass.index_, .gen_ = pass.gen_};
    rc_gl_encoder *e = rc_genpool_gl_encoder_at(&the_backend.encoders, encoder);

    RC_ASSERT(e->in_render_pass);
    return e;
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

    return view.mip_level_count == 1 && rc_gfx_texture_is_equal(view.texture, the_backend.surface.current);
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
// surface's texture, and no depth attachment.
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


// The formats of desc's colour attachments.
static rc_gl_formats rc_gl_attachment_formats(const rc_gfx_render_pass_desc *desc)
{
    rc_gl_formats attachments = {0};

    for (uint32_t i = 0; i < RC_GFX_MAX_COLOR_ATTACHMENTS; i++) {
        rc_gfx_texture texture = desc->color_attachments[i].view.texture;

        if (!rc_gfx_texture_is_none(texture)) {
            attachments.formats[i] = rc_genpool_gl_texture_get(&the_backend.textures, texture).format;
        }
    }

    return attachments;
}


rc_gfx_render_pass rc_gfx_command_encoder_begin_render_pass(rc_gfx_command_encoder encoder, const rc_gfx_render_pass_desc *desc)
{
    rc_gl_backend *b = &the_backend;
    rc_gl_encoder *e = rc_genpool_gl_encoder_at(&b->encoders, encoder);

    RC_ASSERT(!e->in_render_pass);
    RC_ASSERT(rc_gl_render_pass_desc_is_valid(desc));
    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_BEGIN_RENDER_PASS, .begin_render_pass = *desc});
    e->in_render_pass = true;
    e->pipeline = (rc_gfx_render_pipeline) {0};
    e->attachments = rc_gl_attachment_formats(desc);
    return (rc_gfx_render_pass) {.index_ = encoder.index_, .gen_ = encoder.gen_};
}


void rc_gfx_render_pass_set_pipeline(rc_gfx_render_pass pass, rc_gfx_render_pipeline pipeline)
{
    rc_gl_encoder *e = rc_gl_pass_encoder(pass);
    const rc_gl_pipeline *p = rc_genpool_gl_pipeline_at_const(&the_backend.pipelines, pipeline);

    // The pipeline must draw to just the pass's attachments, in their formats
    for (uint32_t i = 0; i < RC_GFX_MAX_COLOR_ATTACHMENTS; i++) {
        RC_ASSERT(p->targets.formats[i] == e->attachments.formats[i]);
    }

    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_SET_PIPELINE, .set_pipeline = pipeline});
    e->pipeline = pipeline;
}


void rc_gfx_render_pass_draw(rc_gfx_render_pass pass, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
                             uint32_t first_instance)
{
    rc_gl_encoder *e = rc_gl_pass_encoder(pass);
    rc_gl_draw draw = {
        .vertex_count = (GLsizei)vertex_count,
        .instance_count = (GLsizei)instance_count,
        .first_vertex = (GLint)first_vertex
    };

    RC_ASSERT(!rc_gfx_render_pipeline_is_none(e->pipeline));

    // GL takes signed counts. A first instance is not supported yet, so asserted.
    RC_ASSERT(vertex_count <= INT32_MAX && instance_count <= INT32_MAX && first_vertex <= INT32_MAX);
    RC_ASSERT(first_instance == 0);
    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_DRAW, .draw = draw});
}


void rc_gfx_render_pass_end(rc_gfx_render_pass pass)
{
    rc_gl_encoder *e = rc_gl_pass_encoder(pass);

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

// Start a render pass on the surface's texture: clear it, or keep what it holds, which is zeros if
// nothing has drawn to it this frame. As in WebGPU, the viewport covers the attachment and nothing
// is scissored.
static void rc_gl_begin_render_pass(const rc_gfx_render_pass_desc *desc)
{
    rc_gl_surface *s = &the_backend.surface;
    const rc_gfx_color_attachment *attachment = &desc->color_attachments[0];

    // A texture released, or a surface texture presented, since the pass was recorded
    RC_ASSERT(rc_gl_render_pass_desc_is_valid(desc));

    rc_vec2i size = rc_genpool_gl_texture_get(&the_backend.textures, attachment->view.texture).size;

    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s->framebuffer);
    if (attachment->load_op != RC_GFX_LOAD_OP_LOAD) {
        rc_gl_clear_color(attachment->clear_value);
    }
    else if (!s->drawn) {
        rc_gl_clear_color((rc_gfx_color) {0});
    }

    rc_glDisable(GL_SCISSOR_TEST);
    rc_glViewport(0, 0, size.x, size.y);
    s->drawn = true;
}


// Draw with pipeline from now on. Returns its draw mode.
static GLenum rc_gl_set_pipeline(rc_gfx_render_pipeline pipeline)
{
    // A pipeline released since it was recorded is caught here
    rc_gl_pipeline p = rc_genpool_gl_pipeline_get(&the_backend.pipelines, pipeline);

    rc_glUseProgram(p.program);
    rc_glBindVertexArray(p.vertex_array);
    rc_glFrontFace(p.front_face);
    if (p.cull_face) {
        rc_glEnable(GL_CULL_FACE);
        rc_glCullFace(p.cull_face);
    }
    else {
        rc_glDisable(GL_CULL_FACE);
    }

    return p.mode;
}


// End a render pass: let GL drop the attachment if it need not keep it, after which it reads as
// zeros again.
static void rc_gl_end_render_pass(const rc_gfx_render_pass_desc *desc)
{
    if (desc->color_attachments[0].store_op == RC_GFX_STORE_OP_DISCARD) {
        GLenum attachment = GL_COLOR_ATTACHMENT0;

        rc_glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &attachment);
        the_backend.surface.drawn = false;
    }
}


// Make the GL calls the commands stand for.
static void rc_gl_replay(rc_view_gl_command commands)
{
    const rc_gfx_render_pass_desc *pass = NULL;
    GLenum mode = 0;

    for (uint32_t i = 0; i < commands.num; i++) {
        const rc_gl_command *command = rc_view_gl_command_at(commands, i);

        switch ((rc_gl_command_type)command->type) {
            case RC_GL_COMMAND_TYPE_BEGIN_RENDER_PASS:
                pass = &command->begin_render_pass;
                rc_gl_begin_render_pass(pass);
                break;

            case RC_GL_COMMAND_TYPE_SET_PIPELINE:
                mode = rc_gl_set_pipeline(command->set_pipeline);
                break;

            case RC_GL_COMMAND_TYPE_DRAW:
                rc_glDrawArraysInstanced(mode, command->draw.first_vertex, command->draw.vertex_count, command->draw.instance_count);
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
