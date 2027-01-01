// gfx/gl/backend.h
//
// Private to the OpenGL ES 3.0 backend: its objects, the commands encoders record, and the state
// its files share. gfx.c holds the device, the surface, buffers and framebuffers; format.c the
// table of texture formats; texture.c textures, their views and contents, writes to them, and
// samplers; pipeline.c shader modules, pipelines, their layouts and bind groups; commands.c
// recording and replay; present.c the draws that copy one texture to another, converting its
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

// The widest and highest a texture can be, in WebGPU's compatibility mode. The surface's can be
// bigger, as its window can.
#define RC_GL_MAX_TEXTURE_SIZE 4096

// The widest, highest and deepest a 3D texture can be, and the most layers a 2D one can have, in
// WebGPU's compatibility mode.
#define RC_GL_MAX_3D_TEXTURE_SIZE 2048
#define RC_GL_MAX_ARRAY_LAYERS 256

// The most mips a texture can have: those of one RC_GL_MAX_TEXTURE_SIZE wide, down to one texel.
#define RC_GL_MAX_MIPS 13

// The largest uniform buffer binding ES 3.0 and WebGL2 promise (GL_MAX_UNIFORM_BLOCK_SIZE).
#define RC_GL_MAX_UNIFORM_BINDING_SIZE 16384u

// WebGPU's alignment for a uniform buffer binding's offset.
#define RC_GL_UNIFORM_OFFSET_ALIGNMENT 256u

// The largest vertex buffer stride WebGL allows, where WebGPU allows 2048.
#define RC_GL_MAX_VERTEX_STRIDE 255u

// The most pairs of a texture and a sampler, each taking a texture unit, that ES 3.0 and WebGL2
// promise one stage (GL_MAX_TEXTURE_IMAGE_UNITS), and a pipeline's two together.
#define RC_GL_MAX_STAGE_TEXTURE_UNITS 16
#define RC_GL_MAX_TEXTURE_UNITS 32

// Every rc_gfx_texture_usage bit.
#define RC_GL_TEXTURE_USAGES \
    (RC_GFX_TEXTURE_USAGE_COPY_DST | RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING | RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT)

// ---- formats ----

// Whether a texture's format can be drawn to: never (as in WebGPU), always, or with an extension,
// EXT_color_buffer_float, or for 16-bit floats EXT_color_buffer_half_float will do.
typedef enum rc_gl_drawing {
    RC_GL_DRAWING_NONE = 0,
    RC_GL_DRAWING_ALWAYS,
    RC_GL_DRAWING_HALF_FLOAT,
    RC_GL_DRAWING_FLOAT
} rc_gl_drawing;

// What a texture format is in GL, and what can be done with it.
typedef struct rc_gl_format {
    GLenum internal_format;
    GLenum format;        // with type, how its texels lie in memory
    GLenum type;
    uint8_t sample_type;  // rc_shader_sample: what a shader reads it as; FLOAT for normalised ones
    uint8_t texel_size;   // in bytes
    uint8_t channels;
    uint8_t drawing;      // rc_gl_drawing
    uint8_t twin;         // rc_gfx_texture_format: the same but for being sRGB or not, or NONE
    bool filterable;      // it can be read through a filtering sampler
    bool blendable;       // what is drawn to it can be blended with what it holds
    bool writable;        // rc_gfx_queue_write_texture can write it
    bool bgra;            // red and blue are swapped in memory
} rc_gl_format;

// The row for format, an rc_gfx_texture_format that isn't NONE.
rc_gl_format rc_gl_format_of(uint8_t format);

// ---- commands ----

typedef enum rc_gl_command_type {
    RC_GL_COMMAND_TYPE_NONE = 0,
    RC_GL_COMMAND_TYPE_BEGIN_RENDER_PASS,
    RC_GL_COMMAND_TYPE_SET_PIPELINE,
    RC_GL_COMMAND_TYPE_SET_BIND_GROUP,
    RC_GL_COMMAND_TYPE_SET_VERTEX_BUFFER,
    RC_GL_COMMAND_TYPE_SET_BLEND_CONSTANT,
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

// One recorded command, for submit to replay. A render pass's descriptor is far bigger than any
// other command, so it is kept apart, and the command that begins the pass has its index.
typedef struct rc_gl_command {
    uint8_t type;  // rc_gl_command_type
    union {
        uint32_t begin_render_pass;
        rc_gfx_render_pipeline set_pipeline;
        rc_gl_set_bind_group set_bind_group;
        rc_gl_set_vertex_buffer set_vertex_buffer;
        rc_gfx_color set_blend_constant;
        rc_gl_draw draw;
    };
} rc_gl_command;

#define RC_ARRAY_TYPE rc_gl_command
#define RC_ARRAY_NAME gl_command
#include "richc/array.template.h"

#define RC_ARRAY_TYPE rc_gfx_render_pass_desc
#define RC_ARRAY_NAME gl_render_pass_desc
#include "richc/array.template.h"

// What an encoder records: its commands, and the descriptors of its render passes, in order.
typedef struct rc_gl_recording {
    rc_array_gl_command commands;
    rc_array_gl_render_pass_desc passes;
} rc_gl_recording;

#define RC_ARRAY_TYPE rc_gl_recording
#define RC_ARRAY_NAME gl_recording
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
// when it is first needed, so one never used costs nothing.
typedef struct rc_gl_storage {
    GLuint names[RC_GL_ENCODING_COUNT];  // by rc_gl_encoding, 0 until made
} rc_gl_storage;

// A texture: its GL textures, and which of them hold each mip's contents. Drawing or writing leaves
// a mip in one, and reading through the other encoding copies it there too. None holds it at first,
// or once it is discarded: WebGPU's read as zeros then, where GL's are undefined, so whatever would
// show them clears them to zeros first. All of a mip's layers, or slices, are held alike, so what
// changes one of them first has the GL texture it changes hold the others too.
typedef struct rc_gl_texture {
    rc_gl_storage storage;
    rc_vec3i size;              // the first mip's; z is its depth, or how many layers it has
    uint32_t mip_level_count;
    uint32_t usage;             // rc_gfx_texture_usage bits
    uint8_t format;             // rc_gfx_texture_format
    uint8_t twin;               // rc_gfx_texture_format: format's twin, if views can have it, or NONE
    uint8_t binding_dimension;  // rc_gfx_texture_view_dimension: what shaders read it as
    bool surface;               // the surface's, which owns it

    // For each mip, a bit for each rc_gl_encoding whose GL texture holds its contents
    uint8_t holders[RC_GL_MAX_MIPS];
} rc_gl_texture;

// One image in a GL texture, as a framebuffer draws to: a mip of one layer, a cube's face, or a 3D
// texture's slice. A name of 0 is none.
typedef struct rc_gl_image {
    GLuint name;
    GLenum target;  // what the GL texture is: GL_TEXTURE_2D, say
    uint32_t level;
    uint32_t layer;
} rc_gl_image;

// A sampler: its GL sampler object, and whether it compares.
typedef struct rc_gl_sampler {
    GLuint name;
    bool comparison;
} rc_gl_sampler;

// A mapped buffer's contents, in an arena of their own, which unmap uploads. {0} when not mapped.
typedef struct rc_gl_mapping {
    rc_arena arena;
    rc_span_bytes contents;
} rc_gl_mapping;

// A buffer: its GL buffer, its contents while it is mapped, and how many times the commands not yet
// submitted set it as a vertex buffer.
typedef struct rc_gl_buffer {
    GLuint name;
    uint32_t size;
    uint32_t usage;  // rc_gfx_buffer_usage bits
    uint32_t recorded_count;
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
    uint8_t type;         // rc_shader_binding_type; NONE past the last
    uint8_t point;        // a uniform buffer's GL binding point
    uint8_t sample_type;  // a texture's rc_shader_sample
    uint8_t dimension;    // a texture's rc_gfx_texture_view_dimension
    bool filtered;        // a texture read with a sampler, so its format must be filterable
} rc_gl_layout_entry;

// One group of a pipeline's 'auto' layout, in binding order, owned by the pipeline.
typedef struct rc_gl_bind_group_layout {
    rc_gfx_render_pipeline pipeline;
    uint32_t group;
    rc_gl_layout_entry entries[RC_GFX_MAX_BIND_GROUP_ENTRIES];
} rc_gl_bind_group_layout;

// One thing a bind group binds: part of a buffer, at its GL binding point, a texture or a sampler.
typedef struct rc_gl_binding {
    uint8_t type;   // rc_shader_binding_type
    uint8_t point;
    rc_gl_buffer_range range;
    rc_gfx_texture_view view;
    rc_gfx_sampler sampler;
} rc_gl_binding;

// A bind group: what it binds, and the pipeline and group whose layout it was made against, which
// it may be used with only.
typedef struct rc_gl_bind_group {
    rc_gfx_render_pipeline pipeline;
    uint32_t group;
    uint32_t binding_count;
    rc_gl_binding bindings[RC_GFX_MAX_BIND_GROUP_ENTRIES];
} rc_gl_bind_group;

// Where a pipeline finds something bound: the group, and the index in its bindings.
typedef struct rc_gl_binding_index {
    uint8_t group;
    uint8_t index;
} rc_gl_binding_index;

// What one of a pipeline's texture units needs: a texture, and the sampler GLSL combines with it,
// unless the shader reads it without one.
typedef struct rc_gl_texture_unit {
    rc_gl_binding_index texture;
    rc_gl_binding_index sampler;
    bool sampled;
} rc_gl_texture_unit;

// A pipeline's texture units, count of them from GL's first.
typedef struct rc_gl_texture_units {
    rc_gl_texture_unit units[RC_GL_MAX_TEXTURE_UNITS];
    uint32_t count;
} rc_gl_texture_units;

// The layouts of the vertex buffers a pipeline reads, by slot.
typedef struct rc_gl_vertex_layouts {
    rc_gfx_vertex_buffer_layout buffers[RC_GFX_MAX_VERTEX_BUFFERS];
} rc_gl_vertex_layouts;

// How a pipeline's draws write to its colour targets, all alike: the write mask, and how they are
// blended, in GL's terms. The equations are 0 if they aren't.
typedef struct rc_gl_color_writes {
    uint32_t mask;  // rc_gfx_color_write bits, 0 for nothing
    GLenum color_equation;
    GLenum color_src;
    GLenum color_dst;
    GLenum alpha_equation;
    GLenum alpha_src;
    GLenum alpha_dst;
} rc_gl_color_writes;

// A render pipeline: its GL program and vertex array, the state a draw sets, the formats it draws
// to, the vertex buffers it reads, its texture units, and its layout's groups: group_count of them,
// up to the last that has a binding, each of which a draw needs a bind group for.
typedef struct rc_gl_pipeline {
    GLuint program;
    GLuint vertex_array;
    GLenum mode;
    GLenum front_face;
    GLenum cull_face;    // 0 to cull nothing
    GLenum depth_func;   // 0 for no depth test
    GLboolean depth_write;
    rc_gl_color_writes color_writes;
    rc_gl_formats targets;
    uint8_t depth_format;  // rc_gfx_texture_format
    rc_gl_vertex_layouts vertex;
    rc_gl_texture_units textures;
    uint32_t group_count;
    rc_gfx_bind_group_layout layouts[RC_GFX_MAX_BIND_GROUPS];
} rc_gl_pipeline;

// A command encoder: what it has recorded, and while it records a render pass, which is the last in
// its recording, what is checked as it does: the pass's formats, and the pipeline, bind groups and
// vertex buffers set.
typedef struct rc_gl_encoder {
    rc_gl_recording recording;
    rc_gl_formats attachments;
    uint8_t depth_format;  // rc_gfx_texture_format
    bool in_render_pass;
    rc_gfx_render_pipeline pipeline;
    rc_gfx_bind_group bind_groups[RC_GFX_MAX_BIND_GROUPS];
    rc_gl_buffer_range vertex_buffers[RC_GFX_MAX_VERTEX_BUFFERS];
} rc_gl_encoder;

// What a finished encoder recorded, waiting to be submitted.
typedef struct rc_gl_command_buffer {
    rc_gl_recording recording;
} rc_gl_command_buffer;

// A framebuffer for a render pass's attachments, by their images.
typedef struct rc_gl_framebuffer {
    rc_gl_image color;
    rc_gl_image depth;
    GLuint framebuffer;
} rc_gl_framebuffer;

#define RC_ARRAY_TYPE rc_gl_framebuffer
#define RC_ARRAY_NAME gl_framebuffer
#include "richc/array.template.h"

#define RC_GENPOOL_TYPE rc_gl_texture
#define RC_GENPOOL_NAME gl_texture
#define RC_GENPOOL_HANDLE rc_gfx_texture
#include "richc/genpool.template.h"

#define RC_GENPOOL_TYPE rc_gl_sampler
#define RC_GENPOOL_NAME gl_sampler
#define RC_GENPOOL_HANDLE rc_gfx_sampler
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
    uint32_t usage;       // rc_gfx_texture_usage bits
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
    rc_genpool_gl_sampler samplers;
    rc_genpool_gl_buffer buffers;
    rc_genpool_gl_shader_module shader_modules;
    rc_genpool_gl_pipeline pipelines;
    rc_genpool_gl_bind_group_layout layouts;
    rc_genpool_gl_bind_group bind_groups;
    rc_genpool_gl_encoder encoders;
    rc_genpool_gl_command_buffer command_buffers;

    // Emptied recordings, for the next encoders
    rc_array_gl_recording spare_recordings;

    // Framebuffers made for render passes, kept until one of their textures goes
    rc_array_gl_framebuffer framebuffers;

    rc_gl_surface surface;

    // The programs for conversion draws, by rc_gl_conversion_index,
    // each made the first time it is needed
    GLuint conversion_programs[RC_GL_CONVERSIONS];

    // The extensions GL has: whether floats can be drawn to, or 16-bit ones at least, and the most
    // a sampler's anisotropy can be, 1 without EXT_texture_filter_anisotropic
    bool draws_floats;
    bool draws_half_floats;
    uint32_t max_anisotropy;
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

// Whether format, an rc_gfx_texture_format, is a depth one.
static inline bool rc_gl_is_depth_format(uint8_t format)
{
    return rc_gl_format_of(format).sample_type == RC_SHADER_SAMPLE_DEPTH;
}

// The encoding of the GL texture for format, an rc_gfx_texture_format.
static inline rc_gl_encoding rc_gl_encoding_of(uint8_t format)
{
    return rc_gl_format_of(format).internal_format == GL_SRGB8_ALPHA8 ? RC_GL_ENCODING_SRGB : RC_GL_ENCODING_PLAIN;
}

// GL's comparison for an rc_gfx_compare_function that isn't NONE.
GLenum rc_gl_compare_func(uint8_t compare);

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

// Check that this GPU can draw to format, one that WebGPU can: some floats need an extension.
// Reported, as from where, then asserted, as nothing can be done without it.
void rc_gl_check_drawable(uint8_t format, rc_str where);

// The twin of format among view_formats, a list of rc_gfx_texture_format ended by the first NONE
// (with only NONE after it), or NONE. Each must be format or its twin, as in WebGPU.
uint8_t rc_gl_twin_among(uint8_t format, const uint8_t view_formats[RC_GFX_MAX_VIEW_FORMATS]);

// A new GL texture for target (GL_TEXTURE_2D, say), of internal_format and size, whose z is depth
// or layers, with levels mips, its contents undefined. Read without a sampler, it shows its texels
// as they are.
GLuint rc_gl_make_texture(GLenum target, GLenum internal_format, rc_vec3i size, uint32_t levels);

// Have the GL texture bound to target show shaders just its count mips from base.
void rc_gl_show_levels(GLenum target, uint32_t base, uint32_t count);

// Delete storage's GL textures, and the framebuffers drawing to them, and zero it.
void rc_gl_release_storage(rc_gl_storage *storage);

// What the GL textures of t are: GL_TEXTURE_2D, say.
GLenum rc_gl_target_of(const rc_gl_texture *t);

// The size of t's mip level. z is its depth, or how many layers it has.
rc_vec3i rc_gl_mip_size(const rc_gl_texture *t, uint32_t level);

// Whether t is a 3D texture.
static inline bool rc_gl_is_volume(const rc_gl_texture *t)
{
    return t->binding_dimension == RC_GFX_TEXTURE_VIEW_DIMENSION_3D;
}

// How many array layers t has: 1 if it is 3D, which has slices instead.
static inline uint32_t rc_gl_layer_count(const rc_gl_texture *t)
{
    return rc_gl_is_volume(t) ? 1 : (uint32_t)t->size.z;
}

// The encoding of a GL texture holding the contents of t's mip level, which must be defined: its
// format's own if it does, or else its twin's.
rc_gl_encoding rc_gl_holder_of(const rc_gl_texture *t, uint32_t level);

// The image to draw to through view, of one mip and layer, or if it is of a 3D texture, its slice
// depth_slice. Its GL texture holds the mip's contents from then on. If keep, or if other layers or
// slices share the mip, it is given them first if it doesn't have them, or zeros if there are none
// to give.
rc_gl_image rc_gl_image_for_drawing(rc_gfx_texture_view view, uint32_t depth_slice, bool keep);

// The GL texture to read through view, given the contents of the view's mips first if it doesn't
// have them, or zeros where they are undefined.
GLuint rc_gl_texture_for_reading(rc_gfx_texture_view view);

// Swap red and blue in each of count texels, of 4 bytes, from RGBA to BGRA or back.
void rc_gl_swap_red_and_blue(uint8_t *texels, uint32_t count);

// Copy mip level of the 2D GL texture source, of size pixels, to the framebuffer bound for drawing,
// as conversion says.
void rc_gl_convert(GLuint source, uint32_t level, rc_vec2i size, rc_gl_conversion conversion);

// The one image of the GL texture name, a 2D one of one mip.
static inline rc_gl_image rc_gl_only_image(GLuint name)
{
    return (rc_gl_image) {.name = name, .target = GL_TEXTURE_2D};
}

// A new GL framebuffer drawing to the images color and depth (zero for none), for the caller to
// delete. It is left bound for drawing.
GLuint rc_gl_make_framebuffer(rc_gl_image color, rc_gl_image depth);

// The framebuffer drawing to the images color and depth, made the first time.
GLuint rc_gl_framebuffer_for(rc_gl_image color, rc_gl_image depth);

// Forget and delete every framebuffer drawing to the GL texture, which is going.
void rc_gl_forget_framebuffers_of(GLuint texture);

// Clear the colour buffer of the framebuffer bound for drawing, which is of format, to colour,
// unlimited by the scissor or the colour mask, as WebGPU's clears are.
void rc_gl_clear_color(rc_gfx_color colour, uint8_t format);

// Clear the depth buffer of the framebuffer bound for drawing to depth, unlimited by the scissor or
// the depth mask, as WebGPU's clears are.
void rc_gl_clear_depth(float depth);

#ifndef NDEBUG
// Report every GL error raised since the last check, as from where, and with no window
// (gfx/headless.h), assert that there are none.
void rc_gl_report_errors(rc_str where);
#endif

#endif // RC_APP_GFX_GL_BACKEND_H_
