// gfx/gl/backend.h
//
// Private to the OpenGL ES 3.0 backend: its objects, the commands encoders record, and the state
// its files share. gfx.c holds the device, the surface, textures, buffers and framebuffers;
// pipeline.c shader modules, pipelines, their layouts and bind groups; commands.c recording,
// replay and the queue; present.c the draws that copy one texture to another, converting its
// colours, and presenting.
//
// There is one device, and a GL context belongs to one thread anyway, so the backend's state is
// one global. Every object lives in a genpool, and its handle indexes the pool. The pools live in
// the backend's arena, and go with it at rc_gfx_deinit.
//
// WebGPU's framebuffer has row 0 at the top, and GL's at the bottom. The GLSL ES vertex shaders
// flip y, and pipelines reverse the front face to match, so what is drawn lies in memory as WebGPU
// would lay it out. The surface's texture is a GL texture of its own, which would show upside down
// in the window, so presenting copies it there flipped (PLAN.md, "Y down on GL").

#ifndef RC_APP_GFX_GL_BACKEND_H_
#define RC_APP_GFX_GL_BACKEND_H_

#include "gfx/gl/gl.h"
#include "richc/gfx/gfx.h"

// How many uniform buffer binding points each bind group has: ES 3.0 and WebGL2 promise 24 at
// least, a quarter each for the 4 groups. Group g's are 6g onwards, in binding order.
#define RC_GL_UNIFORM_BUFFERS_PER_GROUP 6

// The largest uniform buffer binding ES 3.0 and WebGL2 promise (GL_MAX_UNIFORM_BLOCK_SIZE).
#define RC_GL_MAX_UNIFORM_BINDING_SIZE 16384u

// WebGPU's alignment for a uniform buffer binding's offset.
#define RC_GL_UNIFORM_OFFSET_ALIGNMENT 256u

// The largest vertex buffer stride WebGL allows, where WebGPU allows 2048.
#define RC_GL_MAX_VERTEX_STRIDE 255u

// ---- commands ----

typedef enum rc_gl_command_type {
    RC_GL_COMMAND_TYPE_NONE = 0,
    RC_GL_COMMAND_TYPE_BEGIN_RENDER_PASS,
    RC_GL_COMMAND_TYPE_SET_PIPELINE,
    RC_GL_COMMAND_TYPE_SET_BIND_GROUP,
    RC_GL_COMMAND_TYPE_SET_VERTEX_BUFFER,
    RC_GL_COMMAND_TYPE_DRAW,
    RC_GL_COMMAND_TYPE_END_RENDER_PASS
} rc_gl_command_type;

// Part of a buffer: a vertex buffer slot's, or a bind group entry's.
typedef struct rc_gl_buffer_range {
    rc_gfx_buffer buffer;
    uint32_t offset;
    uint32_t size;
} rc_gl_buffer_range;

// A bind group set at a group index.
typedef struct rc_gl_set_bind_group {
    rc_gfx_bind_group group;
    uint32_t index;
} rc_gl_set_bind_group;

// A vertex buffer set at a slot.
typedef struct rc_gl_set_vertex_buffer {
    rc_gl_buffer_range range;
    uint32_t slot;
} rc_gl_set_vertex_buffer;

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
        rc_gl_set_bind_group set_bind_group;
        rc_gl_set_vertex_buffer set_vertex_buffer;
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

// Which of a texture's GL textures:
// the one of its own format's encoding, plain or sRGB, or its twin's.
typedef enum rc_gl_encoding {
    RC_GL_ENCODING_PLAIN = 0,
    RC_GL_ENCODING_SRGB,
    RC_GL_ENCODING_COUNT
} rc_gl_encoding;

// A texture's GL textures. ES 3.0 has no views of another format, so a texture with its format's
// sRGB twin (or plain twin) among its view formats has a GL texture for each encoding, each made
// the first time a render pass draws through a view of that encoding, so one never drawn through
// costs nothing. The contents are in the one drawn to last, and copied to the other when a pass
// loads through a view of it. A texture without a twin has the one GL texture, made the same way.
typedef struct rc_gl_storage {
    GLuint names[RC_GL_ENCODING_COUNT];  // by rc_gl_encoding, 0 until made
    uint8_t current;                     // rc_gl_encoding: the one holding the contents
} rc_gl_storage;

// A texture: its GL textures, its twin, and whether its contents are defined. WebGPU's textures
// start as zeros, and a discarded attachment reads as zeros again, where GL's are undefined, so a
// render pass that loads an undefined texture clears it to zeros first.
typedef struct rc_gl_texture {
    rc_gl_storage storage;
    rc_vec2i size;
    uint32_t mip_level_count;
    uint8_t format;  // rc_gfx_texture_format
    uint8_t twin;    // rc_gfx_texture_format: its format's twin, if among its view formats, or NONE
    bool defined;
    bool surface;    // the surface's, which owns it
} rc_gl_texture;

// A mapped buffer's contents, in an arena of their own, which unmap uploads. {0} when not mapped.
typedef struct rc_gl_mapping {
    rc_arena arena;
    rc_span_bytes contents;
} rc_gl_mapping;

// A buffer: its GL buffer, and its contents while it is mapped.
typedef struct rc_gl_buffer {
    GLuint name;
    uint32_t size;
    uint32_t usage;  // rc_gfx_buffer_usage bits
    rc_gl_mapping mapping;
} rc_gl_buffer;

// A shader module: the package it was made from, which outlives it.
typedef struct rc_gl_shader_module {
    const rc_shader_package *package;
} rc_gl_shader_module;

// The formats of a pipeline's colour targets, or of a render pass's colour attachments, in order.
typedef struct rc_gl_formats {
    uint8_t formats[RC_GFX_MAX_COLOR_ATTACHMENTS];  // rc_gfx_texture_format; NONE past the last
} rc_gl_formats;

// One binding in a bind group layout.
typedef struct rc_gl_layout_entry {
    uint32_t min_size;
    uint16_t binding;
    uint8_t type;   // rc_shader_binding_type; NONE past the last
    uint8_t point;  // its GL uniform buffer binding point
} rc_gl_layout_entry;

// One group of a pipeline's 'auto' layout, in binding order, owned by the pipeline.
typedef struct rc_gl_bind_group_layout {
    rc_gfx_render_pipeline pipeline;
    uint32_t group;
    rc_gl_layout_entry entries[RC_GFX_MAX_BIND_GROUP_ENTRIES];
} rc_gl_bind_group_layout;

// One buffer a bind group binds, at its GL binding point.
typedef struct rc_gl_binding {
    rc_gl_buffer_range range;
    uint8_t point;
} rc_gl_binding;

// A bind group: what it binds, and the pipeline and group whose layout it was made against, which
// it may be used with only.
typedef struct rc_gl_bind_group {
    rc_gfx_render_pipeline pipeline;
    uint32_t group;
    uint32_t binding_count;
    rc_gl_binding bindings[RC_GFX_MAX_BIND_GROUP_ENTRIES];
} rc_gl_bind_group;

// The layouts of the vertex buffers a pipeline reads, by slot.
typedef struct rc_gl_vertex_layouts {
    rc_gfx_vertex_buffer_layout buffers[RC_GFX_MAX_VERTEX_BUFFERS];
} rc_gl_vertex_layouts;

// A render pipeline: its GL program and vertex array, the state a draw sets, the formats it draws
// to, the vertex buffers it reads, and its layout's groups: group_count of them, up to the last
// that has a binding, each of which a draw needs a bind group for.
typedef struct rc_gl_pipeline {
    GLuint program;
    GLuint vertex_array;
    GLenum mode;
    GLenum front_face;
    GLenum cull_face;    // 0 to cull nothing
    GLenum depth_func;   // 0 for no depth test
    GLboolean depth_write;
    rc_gl_formats targets;
    uint8_t depth_format;  // rc_gfx_texture_format
    rc_gl_vertex_layouts vertex;
    uint32_t group_count;
    rc_gfx_bind_group_layout layouts[RC_GFX_MAX_BIND_GROUPS];
} rc_gl_pipeline;

// A command encoder: what it has recorded, and while it records a render pass, what draws check:
// the pass's formats, and the pipeline, bind groups and vertex buffers set.
typedef struct rc_gl_encoder {
    rc_array_gl_command commands;
    rc_gl_formats attachments;
    uint8_t depth_format;  // rc_gfx_texture_format
    bool in_render_pass;
    rc_gfx_render_pipeline pipeline;
    rc_gfx_bind_group bind_groups[RC_GFX_MAX_BIND_GROUPS];
    rc_gl_buffer_range vertex_buffers[RC_GFX_MAX_VERTEX_BUFFERS];
} rc_gl_encoder;

// A finished encoder's commands, waiting to be submitted.
typedef struct rc_gl_command_buffer {
    rc_array_gl_command commands;
} rc_gl_command_buffer;

// A framebuffer for a render pass's attachments, by their GL textures (0 for none).
typedef struct rc_gl_framebuffer {
    GLuint color;
    GLuint depth;
    GLuint framebuffer;
} rc_gl_framebuffer;

#define RC_ARRAY_TYPE rc_gl_framebuffer
#define RC_ARRAY_NAME gl_framebuffer
#include "richc/array.template.h"

#define RC_GENPOOL_TYPE rc_gl_texture
#define RC_GENPOOL_NAME gl_texture
#define RC_GENPOOL_HANDLE rc_gfx_texture
#include "richc/genpool.template.h"

#define RC_GENPOOL_TYPE rc_gl_buffer
#define RC_GENPOOL_NAME gl_buffer
#define RC_GENPOOL_HANDLE rc_gfx_buffer
#include "richc/genpool.template.h"

#define RC_GENPOOL_TYPE rc_gl_shader_module
#define RC_GENPOOL_NAME gl_shader_module
#define RC_GENPOOL_HANDLE rc_gfx_shader_module
#include "richc/genpool.template.h"

#define RC_GENPOOL_TYPE rc_gl_pipeline
#define RC_GENPOOL_NAME gl_pipeline
#define RC_GENPOOL_HANDLE rc_gfx_render_pipeline
#include "richc/genpool.template.h"

#define RC_GENPOOL_TYPE rc_gl_bind_group_layout
#define RC_GENPOOL_NAME gl_bind_group_layout
#define RC_GENPOOL_HANDLE rc_gfx_bind_group_layout
#include "richc/genpool.template.h"

#define RC_GENPOOL_TYPE rc_gl_bind_group
#define RC_GENPOOL_NAME gl_bind_group
#define RC_GENPOOL_HANDLE rc_gfx_bind_group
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

// The surface: its format, twin, colour space and alpha mode once configured, whether the window
// shows display-p3, and the GL textures that hold each frame's texture, kept from frame to frame
// (contents aside) and made again when the window's size or the configuration changes.
typedef struct rc_gl_surface {
    rc_gl_storage storage;
    rc_vec2i size;
    uint8_t format;       // rc_gfx_texture_format
    uint8_t twin;         // rc_gfx_texture_format, or NONE
    uint8_t color_space;  // rc_gfx_color_space
    uint8_t alpha_mode;   // rc_gfx_alpha_mode

    // Whether the window shows display-p3 rather than srgb, as a canvas can (gl_context.h)
    bool window_p3;

    // This frame's texture, or none until render takes it
    rc_gfx_texture current;
} rc_gl_surface;

// What a conversion draw does to each texel as it copies it to another texture: it takes the
// value WebGPU's texture holds (encoding it again if the source is sRGB, which decodes when read),
// converts it from color_space to the colour space the target shows, srgb or display-p3, and
// writes it (decoding it if the target is sRGB, which encodes when written). Copying between a
// texture's GL textures converts nothing but the encodings; presenting converts to the window's.
typedef struct rc_gl_conversion {
    bool srgb_source;
    bool srgb_target;
    uint8_t color_space;  // rc_gfx_color_space of the source's values
    bool target_p3;       // the target shows display-p3, not srgb
    bool premultiplied;   // the colours are multiplied by alpha, so are divided by it to convert
    bool opaque;          // alpha is written as 1
    bool flip;            // row 0 goes to the target's last row
} rc_gl_conversion;

// How many different conversions there are: 2 ways for each bool, 4 colour spaces.
#define RC_GL_CONVERSIONS 256

// Everything the backend holds for the device. {0} is no device.
typedef struct rc_gl_backend {
    bool initialised;

    rc_gl_context context;
    rc_gl_window window;
    rc_arena arena;

    // With no window (gfx/headless.h), the size it stands in for, and the GL texture and
    // framebuffer present draws to in its place; the framebuffer is 0, the window's, otherwise
    rc_vec2i headless_size;
    GLuint stand_in;
    GLuint window_framebuffer;

    rc_genpool_gl_texture textures;
    rc_genpool_gl_buffer buffers;
    rc_genpool_gl_shader_module shader_modules;
    rc_genpool_gl_pipeline pipelines;
    rc_genpool_gl_bind_group_layout layouts;
    rc_genpool_gl_bind_group bind_groups;
    rc_genpool_gl_encoder encoders;
    rc_genpool_gl_command_buffer command_buffers;

    // Emptied command arrays, for the next encoders
    rc_array_gl_command_list spare_commands;

    // Framebuffers made for render passes, kept until one of their textures goes
    rc_array_gl_framebuffer framebuffers;

    rc_gl_surface surface;

    // The programs for conversion draws, by rc_gl_conversion_index,
    // each made the first time it is needed
    GLuint conversion_programs[RC_GL_CONVERSIONS];

    // Whether RGBA16_FLOAT can be drawn to:
    // ES 3.0 and WebGL2 need EXT_color_buffer_float or EXT_color_buffer_half_float
    bool float_attachments;
} rc_gl_backend;

// The device, or {0} if there is none.
extern rc_gl_backend rc_gl_the_backend;

// ---- shared within the backend ----

// How many attributes a vertex buffer layout has: those before the first with no format.
static inline uint32_t rc_gl_attribute_count(const rc_gfx_vertex_buffer_layout *layout)
{
    uint32_t count = 0;

    while (count < RC_GFX_MAX_VERTEX_ATTRIBUTES && layout->attributes[count].format != RC_GFX_VERTEX_FORMAT_NONE) {
        count++;
    }

    return count;
}

// How many floats an rc_gfx_vertex_format holds.
static inline uint32_t rc_gl_vertex_components(uint8_t format)
{
    switch ((rc_gfx_vertex_format)format) {
        case RC_GFX_VERTEX_FORMAT_FLOAT32:
            return 1;
        case RC_GFX_VERTEX_FORMAT_FLOAT32X2:
            return 2;
        case RC_GFX_VERTEX_FORMAT_FLOAT32X3:
            return 3;
        case RC_GFX_VERTEX_FORMAT_FLOAT32X4:
            return 4;
        default:
            RC_UNREACHABLE();
    }
}

// A GL program linked from the GLSL ES 3.00 vertex and fragment shaders, for what. The GLSL is our
// own or our translator's, so a failure is a bug: it is reported, and asserts.
GLuint rc_gl_program_make(rc_str vertex, rc_str fragment, rc_str what);

// Whether format, an rc_gfx_texture_format, is one we can draw colours to.
static inline bool rc_gl_is_colour_format(uint8_t format)
{
    switch ((rc_gfx_texture_format)format) {
        case RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM:
        case RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB:
        case RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM:
        case RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB:
        case RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT:
            return true;
        default:
            return false;
    }
}

// Whether color_space, an rc_gfx_color_space, holds linear values, not ones encoded with sRGB's
// transfer function. The conversion shader's LINEAR_SPACE says the same.
static inline bool rc_gl_is_linear_space(uint8_t color_space)
{
    return color_space == RC_GFX_COLOR_SPACE_SRGB_LINEAR || color_space == RC_GFX_COLOR_SPACE_DISPLAY_P3_LINEAR;
}

// Whether color_space, an rc_gfx_color_space, has display-p3's primaries. The conversion shader's
// P3_SPACE says the same.
static inline bool rc_gl_is_p3_space(uint8_t color_space)
{
    return color_space == RC_GFX_COLOR_SPACE_DISPLAY_P3 || color_space == RC_GFX_COLOR_SPACE_DISPLAY_P3_LINEAR;
}

// Whether a view of format, an rc_gfx_texture_format, may be made of the texture t: format is its
// own, or its twin, if it listed it.
static inline bool rc_gl_is_view_format_of(uint8_t format, const rc_gl_texture *t)
{
    return format == t->format || (format == t->twin && format != RC_GFX_TEXTURE_FORMAT_NONE);
}

// The GL texture of texture to draw to through a view of view_format (colour or depth), made if it
// is new. If keep, it is given the contents first, from the GL texture that holds them,
// if it doesn't.
GLuint rc_gl_texture_name_for(rc_gfx_texture texture, uint8_t view_format, bool keep);

// Copy the GL texture source, of size pixels, to the framebuffer bound for drawing, as conversion
// says. Only its first mip is copied.
void rc_gl_convert(GLuint source, rc_vec2i size, rc_gl_conversion conversion);

// The framebuffer drawing to the GL textures color and depth (0 for none), made the first time.
GLuint rc_gl_framebuffer_for(GLuint color, GLuint depth);

// Clear the colour buffer of the framebuffer bound for drawing to colour, unlimited by the scissor
// or the colour mask, as WebGPU's clears are.
void rc_gl_clear_color(rc_gfx_color colour);

// Clear the depth buffer of the framebuffer bound for drawing to depth, unlimited by the scissor or
// the depth mask, as WebGPU's clears are.
void rc_gl_clear_depth(float depth);

#ifndef NDEBUG
// Report every GL error raised since the last check, as from where.
void rc_gl_report_errors(rc_str where);
#endif

#endif // RC_APP_GFX_GL_BACKEND_H_
