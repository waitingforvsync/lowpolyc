// gfx.h
//
// The GPU, through WebGPU's object model with richc's names, so a program reads almost line for
// line like WebGPU's samples: device.createRenderPipeline({...}) becomes
// rc_gfx_render_pipeline_make(&(rc_gfx_render_pipeline_desc) {...}). Each backend (OpenGL ES 3 /
// WebGL2 first) keeps WebGPU's behaviour, whatever it sits on.
//
// There is one device, so it is global, as the app is: rc_gfx_init makes it, along with its queue
// and the window's surface, and no call takes it. gfx is used only from the app's init, resize,
// render and deinit callbacks.
//
// Objects are handles: small typed structs, where {0} is none. _make creates one and _release
// destroys it at once, as WebGPU's destroy does, except where noted (finish consumes its encoder,
// submit its command buffer). A pipeline keeps what it needs of its shader modules, and a bind
// group of its layout, so those may be released once it is made. But a bind group does not keep the
// buffers, textures and samplers it binds, nor a command buffer anything it uses: release an object
// only after the last submit that uses it, through a bind group or not (asserted).
//
// Descriptors are structs made with designated initialisers, so they read like WebGPU's object
// literals. Fields left out are zero, which means WebGPU's default where it has one: enums have a
// NONE of 0 meaning the default, and a field whose WebGPU default is not zero (a write mask, say)
// takes zero to mean that default too, saying how to get the effect of WebGPU's zero instead.
// Where WebGPU has no default, the field is required, and a zero enum asserts; load and store ops
// are the exception, defaulting to clear and store. Arrays end at their first empty entry, so they
// need no counts, and unlike WebGPU's they can have no gaps.
//
// WebGPU's validation errors are asserts. So is what a backend can't do. OpenGL ES 3 and WebGL2
// have the limits of WebGPU's compatibility mode, which gfx keeps to on every backend, so that a
// program that runs on one runs on all:
//
//   - a texture is at most 4096 texels wide and high (the surface's can be more, if the window is),
//     with at most 256 layers, and a 3D one at most 2048 each way;
//   - a bind group's views of a texture have the one dimension given when it was made, never
//     CUBE_ARRAY, and show all its layers;
//   - one draw's views of the same texture show the same mips;
//   - a pipeline's colour targets all have the same blend state and write mask;
//   - a shader stage uses at most 16 pairs of a texture and a sampler (or no sampler).
//
// Shaders on OpenGL ES 3 and WebGL2 can't read 1D textures at all, so making one asserts there.

#ifndef RC_GFX_GFX_H_
#define RC_GFX_GFX_H_

#include "richc/bytes.h"
#include "richc/math/vec3i.h"
#include "richc/shader/shader.h"

// ---- handles ----

// Generational handles from richc/handle.template.h, so each has _is_none and _is_equal. A handle
// to a released object is caught when it is used.

#define RC_HANDLE_TYPE rc_gfx_buffer
#include "richc/handle.template.h"

#define RC_HANDLE_TYPE rc_gfx_texture
#include "richc/handle.template.h"

#define RC_HANDLE_TYPE rc_gfx_sampler
#include "richc/handle.template.h"

#define RC_HANDLE_TYPE rc_gfx_shader_module
#include "richc/handle.template.h"

#define RC_HANDLE_TYPE rc_gfx_render_pipeline
#include "richc/handle.template.h"

#define RC_HANDLE_TYPE rc_gfx_bind_group_layout
#include "richc/handle.template.h"

#define RC_HANDLE_TYPE rc_gfx_bind_group
#include "richc/handle.template.h"

#define RC_HANDLE_TYPE rc_gfx_command_encoder
#include "richc/handle.template.h"

#define RC_HANDLE_TYPE rc_gfx_render_pass
#include "richc/handle.template.h"

#define RC_HANDLE_TYPE rc_gfx_command_buffer
#include "richc/handle.template.h"

// ---- limits ----

// WebGPU's limits, which size the arrays in descriptors.
#define RC_GFX_MAX_COLOR_ATTACHMENTS 8
#define RC_GFX_MAX_VERTEX_BUFFERS 8
#define RC_GFX_MAX_VERTEX_ATTRIBUTES 16
#define RC_GFX_MAX_BIND_GROUPS 4

// Our limit on the entries in one bind group. WebGPU's is the sum of its per-stage limits.
#define RC_GFX_MAX_BIND_GROUP_ENTRIES 16

// Our limit on a texture's view formats. WebGPU sets none, but a view's format can only be the
// texture's or the one that differs from it in being sRGB, so there are only two to list.
#define RC_GFX_MAX_VIEW_FORMATS 2

// ---- the device ----

// Make the device, its queue and the window's surface (the canvas, on wasm). Returns false if
// there is no usable GPU, having reported why on stderr (the console, on wasm); then nothing else
// in gfx may be called but rc_gfx_deinit.
bool rc_gfx_init(void);

// Release everything still alive, then the device. Optional: rc_app_run does it after deinit.
// Does nothing if there is no device.
void rc_gfx_deinit(void);

// ---- formats ----

// A texture's format: WebGPU's GPUTextureFormat, all but those with stencil and those that need an
// optional feature (compressed formats, and 16-bit normalised ones). The name gives the channels in
// order, with their bits, and how a shader sees them:
//
//   _UNORM           0 to 1                 _UINT, _SINT     integers
//   _SNORM           -1 to 1                _FLOAT, _UFLOAT  floats, or unsigned ones
//
// An sRGB format (_SRGB, WebGPU's -srgb) holds colours encoded as sRGB, which spends its 8 bits
// where the eye sees differences: drawing to it encodes the shader's linear colour, blending
// happens before that, in linear, and reading it decodes. Alpha is linear either way. A texture of
// a format with an sRGB twin may list the twin in its view formats, and be drawn to and read
// through views of either.
//
// Shaders can read every format, but not all through every sampler: integers and 32-bit floats only
// with textureLoad, and depth with that or a comparison sampler. The _SNORM ones, RGB9E5_UFLOAT and
// RG11B10_UFLOAT can't be drawn to, and integers and 32-bit floats can't be blended. OpenGL ES 3
// and WebGL2 need an extension to draw to floats, which nearly all have. DEPTH24_PLUS and
// DEPTH32_FLOAT get their contents only from drawing, not from rc_gfx_queue_write_texture.
typedef enum rc_gfx_texture_format {
    RC_GFX_TEXTURE_FORMAT_NONE = 0,

    // 8 bits a texel
    RC_GFX_TEXTURE_FORMAT_R8_UNORM,
    RC_GFX_TEXTURE_FORMAT_R8_SNORM,
    RC_GFX_TEXTURE_FORMAT_R8_UINT,
    RC_GFX_TEXTURE_FORMAT_R8_SINT,

    // 16 bits
    RC_GFX_TEXTURE_FORMAT_R16_UINT,
    RC_GFX_TEXTURE_FORMAT_R16_SINT,
    RC_GFX_TEXTURE_FORMAT_R16_FLOAT,
    RC_GFX_TEXTURE_FORMAT_RG8_UNORM,
    RC_GFX_TEXTURE_FORMAT_RG8_SNORM,
    RC_GFX_TEXTURE_FORMAT_RG8_UINT,
    RC_GFX_TEXTURE_FORMAT_RG8_SINT,

    // 32 bits
    RC_GFX_TEXTURE_FORMAT_R32_UINT,
    RC_GFX_TEXTURE_FORMAT_R32_SINT,
    RC_GFX_TEXTURE_FORMAT_R32_FLOAT,
    RC_GFX_TEXTURE_FORMAT_RG16_UINT,
    RC_GFX_TEXTURE_FORMAT_RG16_SINT,
    RC_GFX_TEXTURE_FORMAT_RG16_FLOAT,
    RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM,
    RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB,
    RC_GFX_TEXTURE_FORMAT_RGBA8_SNORM,
    RC_GFX_TEXTURE_FORMAT_RGBA8_UINT,
    RC_GFX_TEXTURE_FORMAT_RGBA8_SINT,
    RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM,
    RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB,

    // 32 bits, packed, the first channel in the lowest
    RC_GFX_TEXTURE_FORMAT_RGB9E5_UFLOAT,
    RC_GFX_TEXTURE_FORMAT_RGB10A2_UINT,
    RC_GFX_TEXTURE_FORMAT_RGB10A2_UNORM,
    RC_GFX_TEXTURE_FORMAT_RG11B10_UFLOAT,

    // 64 bits
    RC_GFX_TEXTURE_FORMAT_RG32_UINT,
    RC_GFX_TEXTURE_FORMAT_RG32_SINT,
    RC_GFX_TEXTURE_FORMAT_RG32_FLOAT,
    RC_GFX_TEXTURE_FORMAT_RGBA16_UINT,
    RC_GFX_TEXTURE_FORMAT_RGBA16_SINT,
    RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT,

    // 128 bits
    RC_GFX_TEXTURE_FORMAT_RGBA32_UINT,
    RC_GFX_TEXTURE_FORMAT_RGBA32_SINT,
    RC_GFX_TEXTURE_FORMAT_RGBA32_FLOAT,

    // Depth
    RC_GFX_TEXTURE_FORMAT_DEPTH16_UNORM,
    RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS,
    RC_GFX_TEXTURE_FORMAT_DEPTH32_FLOAT
} rc_gfx_texture_format;

// ---- the surface ----

// The colour space the surface's values are shown in: HTML's PredefinedColorSpace. srgb and
// display-p3 values are encoded with sRGB's transfer function, the _linear ones not; display-p3's
// primaries take in more colours than srgb's. The window shows srgb, or display-p3 where it can (a
// canvas, in a browser with drawingBufferColorSpace), and colours outside what it shows are
// clipped to it.
typedef enum rc_gfx_color_space {
    RC_GFX_COLOR_SPACE_SRGB = 0,
    RC_GFX_COLOR_SPACE_SRGB_LINEAR,
    RC_GFX_COLOR_SPACE_DISPLAY_P3,
    RC_GFX_COLOR_SPACE_DISPLAY_P3_LINEAR
} rc_gfx_color_space;

// How the surface's values beyond what the display shows as white are shown: HTML's
// CanvasToneMappingMode. STANDARD clamps them to it; EXTENDED shows them brighter, on a display
// with headroom for it. No window richc draws to has any yet (neither X11 nor WebGL2 portably shows
// HDR), so EXTENDED is shown as STANDARD.
typedef enum rc_gfx_tone_mapping_mode {
    RC_GFX_TONE_MAPPING_MODE_STANDARD = 0,
    RC_GFX_TONE_MAPPING_MODE_EXTENDED
} rc_gfx_tone_mapping_mode;

// HTML's CanvasToneMapping.
typedef struct rc_gfx_tone_mapping {
    uint8_t mode;  // rc_gfx_tone_mapping_mode
} rc_gfx_tone_mapping;

// What the surface's alpha means: WebGPU's GPUCanvasAlphaMode. OPAQUE ignores it, showing the
// colours as they are. PREMULTIPLIED takes the colours as multiplied by it already
// (half-transparent red is 0.5, 0, 0, 0.5), and composites them over the page behind the canvas;
// natively the window is the page, and black.
typedef enum rc_gfx_alpha_mode {
    RC_GFX_ALPHA_MODE_OPAQUE = 0,
    RC_GFX_ALPHA_MODE_PREMULTIPLIED
} rc_gfx_alpha_mode;

// How the surface is set up: WebGPU's GPUCanvasConfiguration. Its size follows the window's, as a
// canvas's texture follows the canvas.
typedef struct rc_gfx_surface_desc {
    // rc_gfx_texture_format: rc_gfx_surface_preferred_format(), RGBA8_UNORM, BGRA8_UNORM or
    // RGBA16_FLOAT. Never an sRGB format: to draw in linear colour, list the sRGB twin in
    // view_formats and draw through a view of it, as WebGPU does.
    uint8_t format;

    uint32_t usage;  // rc_gfx_texture_usage bits; 0: RENDER_ATTACHMENT, as WebGPU's default is

    // rc_gfx_texture_format: the formats views of each frame's texture may have besides format,
    // ended by the first NONE
    uint8_t view_formats[RC_GFX_MAX_VIEW_FORMATS];

    uint8_t color_space;              // rc_gfx_color_space
    rc_gfx_tone_mapping tone_mapping;
    uint8_t alpha_mode;               // rc_gfx_alpha_mode
} rc_gfx_surface_desc;

// The best format for the surface, an rc_gfx_texture_format, as
// navigator.gpu.getPreferredCanvasFormat() gives: RGBA8_UNORM or BGRA8_UNORM. In the default srgb
// colour space, colours drawn to it go to the screen as they are, as sRGB, so blending happens in
// sRGB. To work in linear colour
// instead, configure the surface with its sRGB twin in view_formats and draw through a view of
// that, as WebGPU does. A uint8_t, as descriptors hold it.
uint8_t rc_gfx_surface_preferred_format(void);

// Set the surface up, before the first render. It may be set up again between frames.
void rc_gfx_surface_configure(const rc_gfx_surface_desc *desc);

// The texture to draw this frame into, owned by the surface (so never released). As with WebGPU's
// canvas, each frame's is a new texture, cleared to zeros, and valid until render returns, when it
// is presented; using an earlier frame's is caught.
rc_gfx_texture rc_gfx_surface_current_texture(void);

// ---- buffers ----

// What a buffer may be used for: bits, WebGPU's GPUBufferUsage values.
typedef enum rc_gfx_buffer_usage {
    RC_GFX_BUFFER_USAGE_COPY_DST = 0x0008,
    RC_GFX_BUFFER_USAGE_VERTEX = 0x0020,
    RC_GFX_BUFFER_USAGE_UNIFORM = 0x0040
} rc_gfx_buffer_usage;

typedef struct rc_gfx_buffer_desc {
    uint32_t size;             // in bytes, a multiple of 4
    uint32_t usage;            // rc_gfx_buffer_usage bits
    bool mapped_at_creation;   // write its contents through rc_gfx_buffer_mapped_range, then unmap
} rc_gfx_buffer_desc;

// A new buffer: zeroed, or mapped if desc asks.
rc_gfx_buffer rc_gfx_buffer_make(const rc_gfx_buffer_desc *desc);

// Destroy the buffer.
void rc_gfx_buffer_release(rc_gfx_buffer buffer);

// The whole of a mapped buffer's contents, to write until it is unmapped.
rc_span_bytes rc_gfx_buffer_mapped_range(rc_gfx_buffer buffer);

// Hand a mapped buffer's contents to the GPU.
void rc_gfx_buffer_unmap(rc_gfx_buffer buffer);

// ---- textures ----

// What a texture may be used for: bits, WebGPU's GPUTextureUsage values.
typedef enum rc_gfx_texture_usage {
    RC_GFX_TEXTURE_USAGE_COPY_DST = 0x02,         // written with rc_gfx_queue_write_texture
    RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING = 0x04,  // read by shaders, through a bind group
    RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT = 0x10
} rc_gfx_texture_usage;

// How many dimensions a texture has. None, the default, is 2D. A 2D texture may have layers, as
// arrays and cubes do.
typedef enum rc_gfx_texture_dimension {
    RC_GFX_TEXTURE_DIMENSION_NONE = 0,
    RC_GFX_TEXTURE_DIMENSION_1D,
    RC_GFX_TEXTURE_DIMENSION_2D,
    RC_GFX_TEXTURE_DIMENSION_3D
} rc_gfx_texture_dimension;

// What a view shows a texture as, which must match how the shader declares it (texture_2d_array,
// say). A cube is 6 layers of a 2D texture, its faces in the order +x, -x, +y, -y, +z, -z.
typedef enum rc_gfx_texture_view_dimension {
    RC_GFX_TEXTURE_VIEW_DIMENSION_NONE = 0,
    RC_GFX_TEXTURE_VIEW_DIMENSION_1D,
    RC_GFX_TEXTURE_VIEW_DIMENSION_2D,
    RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY,
    RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE,
    RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE_ARRAY,
    RC_GFX_TEXTURE_VIEW_DIMENSION_3D
} rc_gfx_texture_view_dimension;

typedef struct rc_gfx_texture_desc {
    rc_vec3i size;             // width, height (0: 1), and depth or array layers (0: 1)
    uint8_t dimension;         // rc_gfx_texture_dimension
    uint8_t format;            // rc_gfx_texture_format
    uint32_t usage;            // rc_gfx_texture_usage bits
    uint32_t mip_level_count;  // 0: 1

    // rc_gfx_texture_format: the formats views may have besides format, ended by the first NONE.
    // Each must be format, or format's sRGB twin (or the plain twin of an sRGB format).
    uint8_t view_formats[RC_GFX_MAX_VIEW_FORMATS];

    // rc_gfx_texture_view_dimension: the one dimension a bind group's views of the texture may
    // have, as in WebGPU's compatibility mode. 0: the texture's own, or for a 2D one, 2D_ARRAY if
    // it has more than one layer. So a cube must say CUBE here, and be square with 6 layers, and an
    // array of one layer must say 2D_ARRAY.
    uint8_t texture_binding_view_dimension;
} rc_gfx_texture_desc;

// A new texture, its contents zeros until drawn to or written.
rc_gfx_texture rc_gfx_texture_make(const rc_gfx_texture_desc *desc);

// Destroy the texture.
void rc_gfx_texture_release(rc_gfx_texture texture);

// Which part of a texture a view sees, and as what. A render pass draws to one mip of one layer. A
// bind group's view may leave out mips, but as in WebGPU's compatibility mode, never layers.
typedef struct rc_gfx_texture_view_desc {
    uint8_t format;  // rc_gfx_texture_format: 0 the texture's, or one of its view formats

    // rc_gfx_texture_view_dimension: 0 the texture's own, or for a 2D one, 2D_ARRAY if it has more
    // than one layer
    uint8_t dimension;
    uint32_t base_mip_level;
    uint32_t mip_level_count;    // 0: the rest
    uint32_t base_array_layer;
    uint32_t array_layer_count;  // 0: the rest for the array dimensions, 6 for CUBE, otherwise 1
} rc_gfx_texture_view_desc;

// A view of a texture: a value, not an object, so it is never released. It is valid while its
// texture is.
typedef struct rc_gfx_texture_view {
    rc_gfx_texture texture;
    uint8_t format;     // rc_gfx_texture_format
    uint8_t dimension;  // rc_gfx_texture_view_dimension
    uint32_t base_mip_level;
    uint32_t mip_level_count;
    uint32_t base_array_layer;
    uint32_t array_layer_count;
} rc_gfx_texture_view;

// A view of part of a texture, or with desc NULL, all of it: texture.createView(desc).
rc_gfx_texture_view rc_gfx_texture_view_make(rc_gfx_texture texture, const rc_gfx_texture_view_desc *desc);

// ---- comparing ----

// How a new value compares with the one stored, for it to pass: a depth test's or a comparison
// sampler's. WebGPU has no default: a depth test must say, and a sampler with none doesn't compare.
typedef enum rc_gfx_compare_function {
    RC_GFX_COMPARE_FUNCTION_NONE = 0,
    RC_GFX_COMPARE_FUNCTION_NEVER,
    RC_GFX_COMPARE_FUNCTION_LESS,
    RC_GFX_COMPARE_FUNCTION_EQUAL,
    RC_GFX_COMPARE_FUNCTION_LESS_EQUAL,
    RC_GFX_COMPARE_FUNCTION_GREATER,
    RC_GFX_COMPARE_FUNCTION_NOT_EQUAL,
    RC_GFX_COMPARE_FUNCTION_GREATER_EQUAL,
    RC_GFX_COMPARE_FUNCTION_ALWAYS
} rc_gfx_compare_function;

// ---- samplers ----

// What a texture shows outside its coordinates 0 to 1. None, the default, clamps to the edge.
typedef enum rc_gfx_address_mode {
    RC_GFX_ADDRESS_MODE_NONE = 0,
    RC_GFX_ADDRESS_MODE_CLAMP_TO_EDGE,
    RC_GFX_ADDRESS_MODE_REPEAT,
    RC_GFX_ADDRESS_MODE_MIRROR_REPEAT
} rc_gfx_address_mode;

// Whether a sample takes the nearest texel, or blends the nearest ones.
// None, the default, takes the nearest.
typedef enum rc_gfx_filter_mode {
    RC_GFX_FILTER_MODE_NONE = 0,
    RC_GFX_FILTER_MODE_NEAREST,
    RC_GFX_FILTER_MODE_LINEAR
} rc_gfx_filter_mode;

// Whether a sample takes the nearest mip, or blends the nearest two.
// None, the default, takes the nearest.
typedef enum rc_gfx_mipmap_filter_mode {
    RC_GFX_MIPMAP_FILTER_MODE_NONE = 0,
    RC_GFX_MIPMAP_FILTER_MODE_NEAREST,
    RC_GFX_MIPMAP_FILTER_MODE_LINEAR
} rc_gfx_mipmap_filter_mode;

typedef struct rc_gfx_sampler_desc {
    uint8_t address_mode_u;   // rc_gfx_address_mode
    uint8_t address_mode_v;   // rc_gfx_address_mode
    uint8_t address_mode_w;   // rc_gfx_address_mode
    uint8_t mag_filter;       // rc_gfx_filter_mode, where texels are larger than pixels
    uint8_t min_filter;       // rc_gfx_filter_mode, where they are smaller
    uint8_t mipmap_filter;    // rc_gfx_mipmap_filter_mode

    // The least and greatest level of detail used, counted in mips from the view's first. A
    // greatest of 0 means 32, so all of them; for WebGPU's 0, which always magnifies the first mip,
    // use a view of one mip, and a min_filter the same as mag_filter.
    float lod_min_clamp;
    float lod_max_clamp;

    uint8_t compare;          // rc_gfx_compare_function: NONE unless it is a comparison sampler
    uint16_t max_anisotropy;  // 0: 1. More needs every filter LINEAR, and is clamped to the GPU's.
} rc_gfx_sampler_desc;

// A new sampler, or with desc NULL, one with every default.
rc_gfx_sampler rc_gfx_sampler_make(const rc_gfx_sampler_desc *desc);

// Destroy the sampler.
void rc_gfx_sampler_release(rc_gfx_sampler sampler);

// ---- shader modules ----

// A shader module made from a package that rc_add_shaders built, which must outlive the module:
// with "shaders/basic.vert.wgsl.h" included, .package = &basic_vert_wgsl.
typedef struct rc_gfx_shader_module_desc {
    const rc_shader_package *package;
} rc_gfx_shader_module_desc;

// A new shader module.
rc_gfx_shader_module rc_gfx_shader_module_make(const rc_gfx_shader_module_desc *desc);

// Destroy the shader module. Pipelines made from it are unaffected.
void rc_gfx_shader_module_release(rc_gfx_shader_module module);

// ---- render pipelines ----

// A vertex attribute's type in its buffer.
typedef enum rc_gfx_vertex_format {
    RC_GFX_VERTEX_FORMAT_NONE = 0,
    RC_GFX_VERTEX_FORMAT_FLOAT32,
    RC_GFX_VERTEX_FORMAT_FLOAT32X2,
    RC_GFX_VERTEX_FORMAT_FLOAT32X3,
    RC_GFX_VERTEX_FORMAT_FLOAT32X4
} rc_gfx_vertex_format;

// Whether a vertex buffer steps per vertex or per instance. None, the default, is per vertex.
typedef enum rc_gfx_vertex_step_mode {
    RC_GFX_VERTEX_STEP_MODE_NONE = 0,
    RC_GFX_VERTEX_STEP_MODE_VERTEX,
    RC_GFX_VERTEX_STEP_MODE_INSTANCE
} rc_gfx_vertex_step_mode;

// One vertex attribute: where it is in each element, and the shader's @location it feeds.
typedef struct rc_gfx_vertex_attribute {
    uint8_t format;  // rc_gfx_vertex_format; NONE ends the list
    uint32_t offset;
    uint32_t shader_location;
} rc_gfx_vertex_attribute;

// One vertex buffer's layout. The list ends at the first with no attributes.
typedef struct rc_gfx_vertex_buffer_layout {
    uint32_t array_stride;
    uint8_t step_mode;  // rc_gfx_vertex_step_mode
    rc_gfx_vertex_attribute attributes[RC_GFX_MAX_VERTEX_ATTRIBUTES];
} rc_gfx_vertex_buffer_layout;

typedef struct rc_gfx_vertex_state {
    rc_gfx_shader_module module;
    rc_str entry_point;  // empty: the module's only vertex entry point
    rc_gfx_vertex_buffer_layout buffers[RC_GFX_MAX_VERTEX_BUFFERS];
} rc_gfx_vertex_state;

// What blending multiplies a colour by: the shader's (src), or the target's (dst). The CONSTANT is
// set by rc_gfx_render_pass_set_blend_constant. None, the default, is ONE for src and ZERO for dst.
// SRC_ALPHA_SATURATED is the lesser of src's alpha and 1 - dst's, for colour, and 1 for alpha.
typedef enum rc_gfx_blend_factor {
    RC_GFX_BLEND_FACTOR_NONE = 0,
    RC_GFX_BLEND_FACTOR_ZERO,
    RC_GFX_BLEND_FACTOR_ONE,
    RC_GFX_BLEND_FACTOR_SRC,
    RC_GFX_BLEND_FACTOR_ONE_MINUS_SRC,
    RC_GFX_BLEND_FACTOR_SRC_ALPHA,
    RC_GFX_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
    RC_GFX_BLEND_FACTOR_DST,
    RC_GFX_BLEND_FACTOR_ONE_MINUS_DST,
    RC_GFX_BLEND_FACTOR_DST_ALPHA,
    RC_GFX_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
    RC_GFX_BLEND_FACTOR_SRC_ALPHA_SATURATED,
    RC_GFX_BLEND_FACTOR_CONSTANT,
    RC_GFX_BLEND_FACTOR_ONE_MINUS_CONSTANT
} rc_gfx_blend_factor;

// How blending combines src and dst, each multiplied by its factor. None, the default, adds them.
// MIN and MAX use no factors, and as in WebGPU both must be ONE, so dst_factor must be given.
typedef enum rc_gfx_blend_operation {
    RC_GFX_BLEND_OPERATION_NONE = 0,
    RC_GFX_BLEND_OPERATION_ADD,
    RC_GFX_BLEND_OPERATION_SUBTRACT,          // src - dst
    RC_GFX_BLEND_OPERATION_REVERSE_SUBTRACT,  // dst - src
    RC_GFX_BLEND_OPERATION_MIN,
    RC_GFX_BLEND_OPERATION_MAX
} rc_gfx_blend_operation;

typedef struct rc_gfx_blend_component {
    uint8_t operation;   // rc_gfx_blend_operation
    uint8_t src_factor;  // rc_gfx_blend_factor
    uint8_t dst_factor;  // rc_gfx_blend_factor
} rc_gfx_blend_component;

// How what is drawn is combined with what is there, its colour and its alpha apart. {0}, WebGPU's
// default of no blending, replaces what is there. Otherwise both must be given, as in WebGPU, so
// that alpha isn't left unblended by mistake: one that is {0} beside one that isn't asserts.
typedef struct rc_gfx_blend_state {
    rc_gfx_blend_component color;
    rc_gfx_blend_component alpha;
} rc_gfx_blend_state;

// The channels drawing writes: bits, WebGPU's GPUColorWrite values, and NOTHING, alone, for its 0,
// with which the shader need not write the target's colour at all.
typedef enum rc_gfx_color_write {
    RC_GFX_COLOR_WRITE_RED = 0x1,
    RC_GFX_COLOR_WRITE_GREEN = 0x2,
    RC_GFX_COLOR_WRITE_BLUE = 0x4,
    RC_GFX_COLOR_WRITE_ALPHA = 0x8,
    RC_GFX_COLOR_WRITE_ALL = 0xF,
    RC_GFX_COLOR_WRITE_NOTHING = 0x10
} rc_gfx_color_write;

// One colour target a pipeline draws to.
typedef struct rc_gfx_color_target_state {
    uint8_t format;       // rc_gfx_texture_format; NONE ends the list
    rc_gfx_blend_state blend;
    uint32_t write_mask;  // rc_gfx_color_write bits; 0: ALL
} rc_gfx_color_target_state;

typedef struct rc_gfx_fragment_state {
    rc_gfx_shader_module module;
    rc_str entry_point;  // empty: the module's only fragment entry point
    rc_gfx_color_target_state targets[RC_GFX_MAX_COLOR_ATTACHMENTS];
} rc_gfx_fragment_state;

// What the vertices make. None, the default, is a triangle list.
typedef enum rc_gfx_primitive_topology {
    RC_GFX_PRIMITIVE_TOPOLOGY_NONE = 0,
    RC_GFX_PRIMITIVE_TOPOLOGY_POINT_LIST,
    RC_GFX_PRIMITIVE_TOPOLOGY_LINE_LIST,
    RC_GFX_PRIMITIVE_TOPOLOGY_LINE_STRIP,
    RC_GFX_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    RC_GFX_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
} rc_gfx_primitive_topology;

// Which winding faces the viewer. None, the default, is counter-clockwise.
typedef enum rc_gfx_front_face {
    RC_GFX_FRONT_FACE_NONE = 0,
    RC_GFX_FRONT_FACE_CCW,
    RC_GFX_FRONT_FACE_CW
} rc_gfx_front_face;

// Which triangles are not drawn. None, the default, draws them all.
typedef enum rc_gfx_cull_mode {
    RC_GFX_CULL_MODE_NONE = 0,
    RC_GFX_CULL_MODE_FRONT,
    RC_GFX_CULL_MODE_BACK
} rc_gfx_cull_mode;

typedef struct rc_gfx_primitive_state {
    uint8_t topology;   // rc_gfx_primitive_topology
    uint8_t front_face; // rc_gfx_front_face
    uint8_t cull_mode;  // rc_gfx_cull_mode
} rc_gfx_primitive_state;

// The depth test. A format of none means the pipeline has no depth attachment.
typedef struct rc_gfx_depth_stencil_state {
    uint8_t format;        // rc_gfx_texture_format
    bool depth_write_enabled;
    uint8_t depth_compare; // rc_gfx_compare_function, required with a format
} rc_gfx_depth_stencil_state;

// A render pipeline. Its layout is always WebGPU's 'auto': made from the bindings its entry
// points use, and read back with rc_gfx_render_pipeline_bind_group_layout.
typedef struct rc_gfx_render_pipeline_desc {
    rc_gfx_vertex_state vertex;
    rc_gfx_fragment_state fragment;
    rc_gfx_primitive_state primitive;
    rc_gfx_depth_stencil_state depth_stencil;
} rc_gfx_render_pipeline_desc;

// A new render pipeline. Its shader modules may be released once it is made.
rc_gfx_render_pipeline rc_gfx_render_pipeline_make(const rc_gfx_render_pipeline_desc *desc);

// Destroy the render pipeline. Bind groups made against its layouts are unaffected.
void rc_gfx_render_pipeline_release(rc_gfx_render_pipeline pipeline);

// The layout of bind group index, owned by the pipeline (so never released). Bind groups made
// against it may be used only with this pipeline, as with WebGPU's 'auto' layouts (asserted).
rc_gfx_bind_group_layout rc_gfx_render_pipeline_bind_group_layout(rc_gfx_render_pipeline pipeline, uint32_t index);

// ---- bind groups ----

// What one binding is bound to: a sampler, a view of a texture, or part of a buffer, from offset,
// size bytes (0: the rest). Only one of the three is set.
typedef struct rc_gfx_binding_resource {
    rc_gfx_sampler sampler;
    rc_gfx_texture_view texture_view;
    rc_gfx_buffer buffer;
    uint32_t offset;  // a multiple of 256
    uint32_t size;
} rc_gfx_binding_resource;

// One entry of a bind group. The list ends at the first with no resource.
typedef struct rc_gfx_bind_group_entry {
    uint32_t binding;
    rc_gfx_binding_resource resource;
} rc_gfx_bind_group_entry;

typedef struct rc_gfx_bind_group_desc {
    rc_gfx_bind_group_layout layout;
    rc_gfx_bind_group_entry entries[RC_GFX_MAX_BIND_GROUP_ENTRIES];
} rc_gfx_bind_group_desc;

// A new bind group. It lives on if its layout's pipeline is released, but it doesn't keep what it
// binds: release those only after the last submit that uses it.
rc_gfx_bind_group rc_gfx_bind_group_make(const rc_gfx_bind_group_desc *desc);

// Destroy the bind group.
void rc_gfx_bind_group_release(rc_gfx_bind_group group);

// ---- render passes ----

// A colour, as WebGPU's GPUColor, in the terms of the format it is written to: 0 to 1 for a _UNORM
// format, any value for a float one, whole numbers for integers, and linear for an sRGB one, which
// encodes it. WebGPU's are doubles: a float holds whole numbers exactly only up to 2^24 (16777216),
// which matters only when clearing a 32-bit integer format to more than that.
typedef struct rc_gfx_color {
    float r;
    float g;
    float b;
    float a;
} rc_gfx_color;

// What a render pass does with an attachment's contents first. None, the default, clears.
typedef enum rc_gfx_load_op {
    RC_GFX_LOAD_OP_NONE = 0,
    RC_GFX_LOAD_OP_CLEAR,
    RC_GFX_LOAD_OP_LOAD
} rc_gfx_load_op;

// What a render pass does with an attachment's contents at the end.
// None, the default, keeps them.
typedef enum rc_gfx_store_op {
    RC_GFX_STORE_OP_NONE = 0,
    RC_GFX_STORE_OP_STORE,
    RC_GFX_STORE_OP_DISCARD
} rc_gfx_store_op;

// One colour attachment of a render pass. The list ends at the first with no view.
typedef struct rc_gfx_color_attachment {
    rc_gfx_texture_view view;
    uint32_t depth_slice;  // the slice of a 3D texture to draw to
    rc_gfx_color clear_value;
    uint8_t load_op;   // rc_gfx_load_op
    uint8_t store_op;  // rc_gfx_store_op
} rc_gfx_color_attachment;

// The depth attachment of a render pass, if it has a view.
typedef struct rc_gfx_depth_stencil_attachment {
    rc_gfx_texture_view view;
    float depth_clear_value;
    uint8_t depth_load_op;   // rc_gfx_load_op
    uint8_t depth_store_op;  // rc_gfx_store_op
} rc_gfx_depth_stencil_attachment;

typedef struct rc_gfx_render_pass_desc {
    rc_gfx_color_attachment color_attachments[RC_GFX_MAX_COLOR_ATTACHMENTS];
    rc_gfx_depth_stencil_attachment depth_stencil_attachment;
} rc_gfx_render_pass_desc;

// Draw with pipeline from now on.
void rc_gfx_render_pass_set_pipeline(rc_gfx_render_pass pass, rc_gfx_render_pipeline pipeline);

// Bind group to the pipeline's group index.
void rc_gfx_render_pass_set_bind_group(rc_gfx_render_pass pass, uint32_t index, rc_gfx_bind_group group);

// Feed vertex buffer slot from buffer, from offset, size bytes (0: the rest).
void rc_gfx_render_pass_set_vertex_buffer(rc_gfx_render_pass pass, uint32_t slot, rc_gfx_buffer buffer, uint32_t offset, uint32_t size);

// Set what the CONSTANT blend factors stand for, until the pass ends. It starts as all zeros.
void rc_gfx_render_pass_set_blend_constant(rc_gfx_render_pass pass, rc_gfx_color color);

// Draw instance_count instances of vertex_count vertices,
// starting from first_vertex and first_instance.
void rc_gfx_render_pass_draw(rc_gfx_render_pass pass, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
                             uint32_t first_instance);

// Finish recording the render pass.
void rc_gfx_render_pass_end(rc_gfx_render_pass pass);

// ---- commands ----

// A new, empty command encoder. Finish it and submit what it recorded, whatever it is, as there is
// no other way to be rid of it.
rc_gfx_command_encoder rc_gfx_command_encoder_make(void);

// Start recording a render pass. Nothing else may be recorded on the encoder until it ends.
rc_gfx_render_pass rc_gfx_command_encoder_begin_render_pass(rc_gfx_command_encoder encoder, const rc_gfx_render_pass_desc *desc);

// Turn everything recorded into a command buffer, consuming the encoder.
rc_gfx_command_buffer rc_gfx_command_encoder_finish(rc_gfx_command_encoder encoder);

// ---- the queue ----

// Run a command buffer on the GPU, consuming it.
void rc_gfx_queue_submit(rc_gfx_command_buffer commands);

// Write data into buffer at offset (both multiples of 4). Command buffers submitted after this
// see the new data, and ones submitted before see the old, wherever they were recorded.
void rc_gfx_queue_write_buffer(rc_gfx_buffer buffer, uint32_t offset, rc_view_bytes data);

// Where in a texture a copy goes: one of its mips, from the texel origin, whose z is the first
// array layer or slice.
typedef struct rc_gfx_texel_copy_texture_info {
    rc_gfx_texture texture;
    uint32_t mip_level;
    rc_vec3i origin;
} rc_gfx_texel_copy_texture_info;

// How texels lie in memory: rows from the top, bytes_per_row apart, from offset. An rc_image's do,
// with its stride. bytes_per_row is required if there is more than one row or layer, and
// rows_per_image, the rows from one layer to the next, if there is more than one layer.
typedef struct rc_gfx_texel_copy_buffer_layout {
    uint32_t offset;
    uint32_t bytes_per_row;
    uint32_t rows_per_image;
} rc_gfx_texel_copy_buffer_layout;

// Write size texels of data, laid out as layout, into a texture. size is width, height (0: 1), and
// depth or array layers (0: 1), as in rc_gfx_texture_desc; to write nothing, make no call. The
// texels are the bytes of the texture's format, whatever they mean, so an sRGB texture takes sRGB
// values as they are. Each layer of a DEPTH16_UNORM texture's mip that is written must be
// written whole. Like rc_gfx_queue_write_buffer, it is seen by the command buffers submitted after
// it, not before.
void rc_gfx_queue_write_texture(rc_gfx_texel_copy_texture_info destination, rc_view_bytes data,
                                rc_gfx_texel_copy_buffer_layout layout, rc_vec3i size);

#endif // RC_GFX_GFX_H_
