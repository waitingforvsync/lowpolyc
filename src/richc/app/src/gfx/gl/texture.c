// texture.c
//
// The OpenGL ES 3.0 backend's textures, their views and contents, samplers, and the queue's writes
// to textures. backend.h says how the backend fits together.

#include "gfx/gl/backend.h"

// About how many bytes a texture is written at a time, where its texels are not written straight
// from the caller's memory.
#define RC_GL_TEXEL_BLOCK 65536u

// ---- GL textures ----

// True if target's images are its layers or slices, which GL's 3D functions take. A cube's are six
// 2D targets, one for each face.
static bool rc_gl_is_layered(GLenum target)
{
    return target == GL_TEXTURE_2D_ARRAY || target == GL_TEXTURE_3D;
}


GLuint rc_gl_make_texture(GLenum target, GLenum internal_format, rc_vec3i size, uint32_t levels)
{
    GLuint texture = 0;

    rc_glGenTextures(1, &texture);
    rc_glBindTexture(target, texture);
    if (rc_gl_is_layered(target)) {
        rc_glTexStorage3D(target, (GLsizei)levels, internal_format, size.x, size.y, size.z);
    }
    else {
        rc_glTexStorage2D(target, (GLsizei)levels, internal_format, size.x, size.y);
    }

    // For shaders that read it without a sampler: integers and 32-bit floats read as zeros with
    // any other filter, GL's default included
    rc_glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    rc_glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    rc_glBindTexture(target, 0);
    return texture;
}


void rc_gl_show_levels(GLenum target, uint32_t base, uint32_t count)
{
    rc_glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, (GLint)base);
    rc_glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, (GLint)(base + count - 1));
}


GLenum rc_gl_target_of(const rc_gl_texture *t)
{
    switch ((rc_gfx_texture_view_dimension)t->binding_dimension) {
        case RC_GFX_TEXTURE_VIEW_DIMENSION_2D:
            return GL_TEXTURE_2D;
        case RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY:
            return GL_TEXTURE_2D_ARRAY;
        case RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE:
            return GL_TEXTURE_CUBE_MAP;
        case RC_GFX_TEXTURE_VIEW_DIMENSION_3D:
            return GL_TEXTURE_3D;
        default:
            RC_UNREACHABLE();
    }
}


rc_vec3i rc_gl_mip_size(const rc_gl_texture *t, uint32_t level)
{
    return (rc_vec3i) {
        .x = rc_max_i32(t->size.x >> level, 1),
        .y = rc_max_i32(t->size.y >> level, 1),
        .z = rc_gl_is_volume(t) ? rc_max_i32(t->size.z >> level, 1) : t->size.z
    };
}


void rc_gl_release_storage(rc_gl_storage *storage)
{
    for (uint32_t i = 0; i < RC_GL_ENCODING_COUNT; i++) {
        if (storage->names[i]) {
            rc_gl_forget_framebuffers_of(storage->names[i]);
            rc_glDeleteTextures(1, &storage->names[i]);
        }
    }

    *storage = (rc_gl_storage) {0};
}


// ---- writing texels ----

void rc_gl_swap_red_and_blue(uint8_t *texels, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        uint8_t red = texels[4 * i];

        texels[4 * i] = texels[4 * i + 2];
        texels[4 * i + 2] = red;
    }
}


// Texels in memory: rows from the first, stride bytes apart, or NULL for zeros.
typedef struct rc_gl_texels {
    const uint8_t *data;
    uint32_t stride;
} rc_gl_texels;

// Part of an image.
typedef struct rc_gl_region {
    rc_vec2i origin;
    rc_vec2i size;
} rc_gl_region;

// Write region of image, of format f, whose GL texture is bound, from texels packed with no gaps
// between its rows.
static void rc_gl_write_packed(rc_gl_image image, rc_gl_format f, rc_gl_region region, const uint8_t *texels)
{
    GLint level = (GLint)image.level;
    GLint layer = (GLint)image.layer;
    rc_vec2i origin = region.origin;
    rc_vec2i size = region.size;

    if (rc_gl_is_layered(image.target)) {
        rc_glTexSubImage3D(image.target, level, origin.x, origin.y, layer, size.x, size.y, 1, f.format, f.type, texels);
    }
    else {
        bool cube = image.target == GL_TEXTURE_CUBE_MAP;
        GLenum target = cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + image.layer : image.target;

        rc_glTexSubImage2D(target, level, origin.x, origin.y, size.x, size.y, f.format, f.type, texels);
    }
}


// Pack rows of texels, from row first, into block, row_size bytes each, as GL holds f's.
static void rc_gl_pack_rows(rc_gl_format f, rc_gl_texels texels, uint32_t first, uint32_t rows, uint32_t row_size, uint8_t *block)
{
    for (uint32_t y = 0; y < rows; y++) {
        rc_memcpy(block + (size_t)y * row_size, texels.data + (size_t)(first + y) * texels.stride, row_size);
    }

    if (f.bgra) {
        rc_gl_swap_red_and_blue(block, rows * (row_size / 4));
    }
}


// Write region of image, of format f, whose GL texture is bound, from texels, a block of rows at a
// time, each packed in scratch memory first (or left as zeros, if texels has no data).
static void rc_gl_write_in_blocks(rc_gl_image image, rc_gl_format f, rc_gl_region region, rc_gl_texels texels)
{
    rc_arena scratch = rc_gl_the_backend.arena;
    uint32_t row_size = (uint32_t)region.size.x * f.texel_size;
    uint32_t rows = (uint32_t)region.size.y;
    uint32_t block_rows = rc_min_u32(rc_max_u32(RC_GL_TEXEL_BLOCK / row_size, 1), rows);
    uint8_t *block = rc_arena_alloc_zero(&scratch, block_rows * row_size);

    for (uint32_t first = 0; first < rows; first += block_rows) {
        uint32_t count = rc_min_u32(block_rows, rows - first);
        rc_gl_region part = {
            .origin = {.x = region.origin.x, .y = region.origin.y + (int32_t)first},
            .size = {.x = region.size.x, .y = (int32_t)count}
        };

        if (texels.data) {
            rc_gl_pack_rows(f, texels, first, count, row_size, block);
        }

        rc_gl_write_packed(image, f, part, block);
    }
}


// Write region of image, of format f, from texels.
static void rc_gl_write_texels(rc_gl_image image, rc_gl_format f, rc_gl_region region, rc_gl_texels texels)
{
    uint32_t row_size = (uint32_t)region.size.x * f.texel_size;
    bool packed = texels.data && texels.stride == row_size;

    rc_glBindTexture(image.target, image.name);
    if (packed && !f.bgra) {
        rc_gl_write_packed(image, f, region, texels.data);
    }
    else {
        rc_gl_write_in_blocks(image, f, region, texels);
    }

    rc_glBindTexture(image.target, 0);
}


// ---- contents ----

// The bit in a texture's holders for encoding.
static uint8_t rc_gl_holder_bit(rc_gl_encoding encoding)
{
    return (uint8_t)(1u << encoding);
}


rc_gl_encoding rc_gl_holder_of(const rc_gl_texture *t, uint32_t level)
{
    rc_gl_encoding own = rc_gl_encoding_of(t->format);
    rc_gl_encoding other = own == RC_GL_ENCODING_PLAIN ? RC_GL_ENCODING_SRGB : RC_GL_ENCODING_PLAIN;

    RC_ASSERT(t->holders[level] != 0);
    return (t->holders[level] & rc_gl_holder_bit(own)) ? own : other;
}


// t's GL texture for encoding, made if it is new.
static GLuint rc_gl_name_for(rc_gl_texture *t, rc_gl_encoding encoding)
{
    if (!t->storage.names[encoding]) {
        uint8_t format = encoding == rc_gl_encoding_of(t->format) ? t->format : t->twin;
        GLenum internal_format = rc_gl_format_of(format).internal_format;

        t->storage.names[encoding] = rc_gl_make_texture(rc_gl_target_of(t), internal_format, t->size, t->mip_level_count);
    }

    return t->storage.names[encoding];
}


// The image at level and layer (or slice) of t's GL texture for encoding.
static rc_gl_image rc_gl_image_of(rc_gl_texture *t, rc_gl_encoding encoding, uint32_t level, uint32_t layer)
{
    return (rc_gl_image) {.name = rc_gl_name_for(t, encoding), .target = rc_gl_target_of(t), .level = level, .layer = layer};
}


// Copy the image source, of size texels, to the 2D GL texture flat, which has the same format and
// one mip.
static void rc_gl_flatten(rc_gl_image source, GLuint flat, rc_vec3i size)
{
    GLuint framebuffer = rc_gl_make_framebuffer(source, (rc_gl_image) {0});

    rc_glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
    rc_glBindTexture(GL_TEXTURE_2D, flat);
    rc_glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, size.x, size.y);
    rc_glBindTexture(GL_TEXTURE_2D, 0);
    rc_glDeleteFramebuffers(1, &framebuffer);
}


// Give t's GL texture for encoding the contents of mip level too, from the one holding them. The
// framebuffers are deleted once used, as keeping two for every layer of a deep texture would slow
// down each search for a render pass's.
static void rc_gl_copy_contents(rc_gl_texture *t, rc_gl_encoding encoding, uint32_t level)
{
    rc_gl_encoding holder = rc_gl_holder_of(t, level);
    rc_gl_conversion conversion = {
        .srgb_source = holder == RC_GL_ENCODING_SRGB,
        .srgb_target = encoding == RC_GL_ENCODING_SRGB
    };
    rc_vec3i size = rc_gl_mip_size(t, level);

    // A conversion draw reads a 2D texture, so the layers of any other go by way of one
    bool flattened = rc_gl_target_of(t) != GL_TEXTURE_2D;
    GLenum internal_format = conversion.srgb_source ? GL_SRGB8_ALPHA8 : GL_RGBA8;
    GLuint source = flattened ? rc_gl_make_texture(GL_TEXTURE_2D, internal_format, size, 1) : t->storage.names[holder];
    uint32_t source_level = flattened ? 0 : level;

    for (uint32_t layer = 0; layer < (uint32_t)size.z; layer++) {
        if (flattened) {
            rc_gl_flatten(rc_gl_image_of(t, holder, level, layer), source, size);
        }

        GLuint framebuffer = rc_gl_make_framebuffer(rc_gl_image_of(t, encoding, level, layer), (rc_gl_image) {0});

        rc_gl_convert(source, source_level, rc_vec2i_make(size.x, size.y), conversion);
        rc_glDeleteFramebuffers(1, &framebuffer);
    }

    if (flattened) {
        rc_glDeleteTextures(1, &source);
    }

    t->holders[level] |= rc_gl_holder_bit(encoding);
}


// Give mip level of t's GL texture for encoding zeros, as its contents are undefined.
static void rc_gl_fill_mip_with_zeros(rc_gl_texture *t, rc_gl_encoding encoding, uint32_t level)
{
    rc_vec3i size = rc_gl_mip_size(t, level);
    rc_gl_region whole = {.size = {.x = size.x, .y = size.y}};

    for (uint32_t layer = 0; layer < (uint32_t)size.z; layer++) {
        rc_gl_write_texels(rc_gl_image_of(t, encoding, level, layer), rc_gl_format_of(t->format), whole, (rc_gl_texels) {0});
    }

    t->holders[level] = rc_gl_holder_bit(encoding);
}


// Give t's GL texture for encoding the contents of mip level, if it doesn't have them, which are
// zeros if nothing has defined them.
static void rc_gl_have_contents(rc_gl_texture *t, rc_gl_encoding encoding, uint32_t level)
{
    if (t->holders[level] == 0) {
        rc_gl_fill_mip_with_zeros(t, encoding, level);
    }
    else if (!(t->holders[level] & rc_gl_holder_bit(encoding))) {
        rc_gl_copy_contents(t, encoding, level);
    }
}


rc_gl_image rc_gl_image_for_drawing(rc_gfx_texture_view view, uint32_t depth_slice, bool keep)
{
    rc_gl_texture *t = rc_genpool_gl_texture_at(&rc_gl_the_backend.textures, view.texture);
    rc_gl_encoding encoding = rc_gl_encoding_of(view.format);
    uint32_t level = view.base_mip_level;

    if (keep || rc_gl_mip_size(t, level).z > 1) {
        rc_gl_have_contents(t, encoding, level);
    }

    t->holders[level] = rc_gl_holder_bit(encoding);
    return rc_gl_image_of(t, encoding, level, view.base_array_layer + depth_slice);
}


GLuint rc_gl_texture_for_reading(rc_gfx_texture_view view)
{
    rc_gl_texture *t = rc_genpool_gl_texture_at(&rc_gl_the_backend.textures, view.texture);
    rc_gl_encoding encoding = rc_gl_encoding_of(view.format);

    for (uint32_t i = 0; i < view.mip_level_count; i++) {
        rc_gl_have_contents(t, encoding, view.base_mip_level + i);
    }

    return rc_gl_name_for(t, encoding);
}


// The encoding of the GL texture of t to write part or all (whole) of mip level of, which holds its
// contents from then on. A write of part of it keeps the rest.
static rc_gl_encoding rc_gl_encoding_for_writing(rc_gl_texture *t, uint32_t level, bool whole)
{
    // Texels are bytes to a write, so it goes to whichever GL texture has the rest
    rc_gl_encoding encoding = t->holders[level] ? rc_gl_holder_of(t, level) : rc_gl_encoding_of(t->format);

    if (!whole) {
        rc_gl_have_contents(t, encoding, level);
    }

    t->holders[level] = rc_gl_holder_bit(encoding);
    return encoding;
}


// ---- textures ----

// The size desc gives a texture, with what it leaves out as 1.
static rc_vec3i rc_gl_size_of(const rc_gfx_texture_desc *desc)
{
    return (rc_vec3i) {
        .x = desc->size.x,
        .y = desc->size.y ? desc->size.y : 1,
        .z = desc->size.z ? desc->size.z : 1
    };
}


// A texture's own rc_gfx_texture_view_dimension, which views have unless they say: that of a 3D one
// if volume, or else of a 2D one of layers layers.
static uint8_t rc_gl_own_dimension(bool volume, int32_t layers)
{
    if (volume) {
        return RC_GFX_TEXTURE_VIEW_DIMENSION_3D;
    }

    return layers > 1 ? RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY : RC_GFX_TEXTURE_VIEW_DIMENSION_2D;
}


// The rc_gfx_texture_view_dimension bind groups' views have of the texture desc describes.
static uint8_t rc_gl_binding_dimension_of(const rc_gfx_texture_desc *desc)
{
    uint8_t own = rc_gl_own_dimension(desc->dimension == RC_GFX_TEXTURE_DIMENSION_3D, desc->size.z);

    return desc->texture_binding_view_dimension ? desc->texture_binding_view_dimension : own;
}


// Check that a texture with desc's dimension, which can't be 1D on GL, can be size, and have
// desc's mips.
static void rc_gl_check_texture_size(const rc_gfx_texture_desc *desc, rc_vec3i size)
{
    bool volume = desc->dimension == RC_GFX_TEXTURE_DIMENSION_3D;
    int32_t max_side = volume ? RC_GL_MAX_3D_TEXTURE_SIZE : RC_GL_MAX_TEXTURE_SIZE;
    int32_t max_depth = volume ? RC_GL_MAX_3D_TEXTURE_SIZE : RC_GL_MAX_ARRAY_LAYERS;
    int32_t longest = rc_max_i32(rc_max_i32(size.x, size.y), volume ? size.z : 1);

    RC_ASSERT(volume || desc->dimension == RC_GFX_TEXTURE_DIMENSION_NONE || desc->dimension == RC_GFX_TEXTURE_DIMENSION_2D);
    RC_ASSERT(size.x > 0 && size.x <= max_side);
    RC_ASSERT(size.y > 0 && size.y <= max_side);
    RC_ASSERT(size.z > 0 && size.z <= max_depth);

    // Each mip is half the last, until the longest side is 1
    RC_ASSERT(desc->mip_level_count <= 32 - rc_clz_u32((uint32_t)longest));
}


// Check that bind groups can have views of binding, an rc_gfx_texture_view_dimension, of a texture
// of desc's dimension and size.
static void rc_gl_check_binding_dimension(const rc_gfx_texture_desc *desc, rc_vec3i size, uint8_t binding)
{
    bool volume = desc->dimension == RC_GFX_TEXTURE_DIMENSION_3D;

    switch ((rc_gfx_texture_view_dimension)binding) {
        case RC_GFX_TEXTURE_VIEW_DIMENSION_2D:
            RC_ASSERT(!volume && size.z == 1);
            break;

        case RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY:
            RC_ASSERT(!volume);
            break;

        case RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE:
            RC_ASSERT(!volume && size.z == 6 && size.x == size.y);
            break;

        case RC_GFX_TEXTURE_VIEW_DIMENSION_3D:
            RC_ASSERT(volume);
            break;

        default:
            RC_UNREACHABLE();
    }
}


// Check that desc describes a texture we can make.
static void rc_gl_check_texture_desc(const rc_gfx_texture_desc *desc)
{
    rc_vec3i size = rc_gl_size_of(desc);

    rc_gl_check_texture_size(desc, size);
    rc_gl_check_binding_dimension(desc, size, rc_gl_binding_dimension_of(desc));
    RC_ASSERT(rc_gl_format_of(desc->format).texel_size > 0);
    RC_ASSERT(desc->dimension != RC_GFX_TEXTURE_DIMENSION_3D || !rc_gl_is_depth_format(desc->format));

    RC_ASSERT(desc->usage != 0 && (desc->usage & ~(uint32_t)RC_GL_TEXTURE_USAGES) == 0);
    if (desc->usage & RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT) {
        rc_gl_check_drawable(desc->format, RC_STR("rc_gfx_texture_make"));
    }
}


rc_gfx_texture rc_gfx_texture_make(const rc_gfx_texture_desc *desc)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    RC_ASSERT(b->initialised);
    RC_ASSERT(desc);
    rc_gl_check_texture_desc(desc);

    rc_gl_texture texture = {
        .size = rc_gl_size_of(desc),
        .mip_level_count = rc_max_u32(desc->mip_level_count, 1),
        .usage = desc->usage,
        .format = desc->format,
        .twin = rc_gl_twin_among(desc->format, desc->view_formats),
        .binding_dimension = rc_gl_binding_dimension_of(desc)
    };

    return rc_genpool_gl_texture_add(&b->textures, texture, &b->arena);
}


void rc_gfx_texture_release(rc_gfx_texture texture)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_texture *t = rc_genpool_gl_texture_at(&b->textures, texture);

    // The surface owns its textures
    RC_ASSERT(!t->surface);
    rc_gl_release_storage(&t->storage);
    rc_genpool_gl_texture_remove(&b->textures, texture);
}


// How many array layers a view of t has from layer base, if it is of dimension, an
// rc_gfx_texture_view_dimension, and doesn't say.
static uint32_t rc_gl_default_layer_count(const rc_gl_texture *t, uint8_t dimension, uint32_t base)
{
    switch ((rc_gfx_texture_view_dimension)dimension) {
        case RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY:
            return rc_gl_layer_count(t) - base;
        case RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE:
            return 6;
        default:
            return 1;
    }
}


// Check that view shows mips and layers that t has, as a dimension they can be seen as. Cube arrays
// can't be, as in WebGPU's compatibility mode, nor 1D textures, as there are none on GL.
static void rc_gl_check_view(const rc_gl_texture *t, rc_gfx_texture_view view)
{
    bool volume = rc_gl_is_volume(t);
    uint32_t layers = rc_gl_layer_count(t);

    RC_ASSERT(view.base_mip_level < t->mip_level_count && view.mip_level_count <= t->mip_level_count - view.base_mip_level);
    RC_ASSERT(view.base_array_layer < layers && view.array_layer_count <= layers - view.base_array_layer);
    switch ((rc_gfx_texture_view_dimension)view.dimension) {
        case RC_GFX_TEXTURE_VIEW_DIMENSION_2D:
            RC_ASSERT(!volume && view.array_layer_count == 1);
            break;

        case RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY:
            RC_ASSERT(!volume);
            break;

        case RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE:
            RC_ASSERT(!volume && view.array_layer_count == 6 && t->size.x == t->size.y);
            break;

        case RC_GFX_TEXTURE_VIEW_DIMENSION_3D:
            RC_ASSERT(volume && view.array_layer_count == 1);
            break;

        default:
            RC_UNREACHABLE();
    }
}


rc_gfx_texture_view rc_gfx_texture_view_make(rc_gfx_texture texture, const rc_gfx_texture_view_desc *desc)
{
    const rc_gl_texture *t = rc_genpool_gl_texture_at_const(&rc_gl_the_backend.textures, texture);
    rc_gfx_texture_view_desc d = desc ? *desc : (rc_gfx_texture_view_desc) {0};
    uint8_t own_dimension = rc_gl_own_dimension(rc_gl_is_volume(t), t->size.z);
    uint8_t dimension = d.dimension ? d.dimension : own_dimension;
    uint32_t rest_of_layers = rc_gl_default_layer_count(t, dimension, d.base_array_layer);
    rc_gfx_texture_view view = {
        .texture = texture,
        .format = d.format ? d.format : t->format,
        .dimension = dimension,
        .base_mip_level = d.base_mip_level,
        .mip_level_count = d.mip_level_count ? d.mip_level_count : t->mip_level_count - d.base_mip_level,
        .base_array_layer = d.base_array_layer,
        .array_layer_count = d.array_layer_count ? d.array_layer_count : rest_of_layers
    };

    RC_ASSERT(rc_gl_is_view_format_of(view.format, t));
    rc_gl_check_view(t, view);
    return view;
}


// ---- samplers ----

// GL's wrap mode for an rc_gfx_address_mode.
static GLint rc_gl_wrap(uint8_t address_mode)
{
    switch ((rc_gfx_address_mode)address_mode) {
        case RC_GFX_ADDRESS_MODE_NONE:
        case RC_GFX_ADDRESS_MODE_CLAMP_TO_EDGE:
            return GL_CLAMP_TO_EDGE;
        case RC_GFX_ADDRESS_MODE_REPEAT:
            return GL_REPEAT;
        case RC_GFX_ADDRESS_MODE_MIRROR_REPEAT:
            return GL_MIRRORED_REPEAT;
        default:
            RC_UNREACHABLE();
    }
}


// GL's minifying filter for an rc_gfx_filter_mode within a mip,
// and an rc_gfx_mipmap_filter_mode between them.
static GLint rc_gl_min_filter(uint8_t min_filter, uint8_t mipmap_filter)
{
    if (mipmap_filter == RC_GFX_MIPMAP_FILTER_MODE_LINEAR) {
        return min_filter == RC_GFX_FILTER_MODE_LINEAR ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
    }

    return min_filter == RC_GFX_FILTER_MODE_LINEAR ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
}


// True if every one of desc's filters is linear, as anisotropy needs.
static bool rc_gl_is_all_linear(const rc_gfx_sampler_desc *desc)
{
    bool within_mips = desc->mag_filter == RC_GFX_FILTER_MODE_LINEAR && desc->min_filter == RC_GFX_FILTER_MODE_LINEAR;

    return within_mips && desc->mipmap_filter == RC_GFX_MIPMAP_FILTER_MODE_LINEAR;
}


// Check that desc is a sampler WebGPU allows.
static void rc_gl_check_sampler_desc(const rc_gfx_sampler_desc *desc)
{
    RC_ASSERT(desc->mag_filter <= RC_GFX_FILTER_MODE_LINEAR && desc->min_filter <= RC_GFX_FILTER_MODE_LINEAR);
    RC_ASSERT(desc->mipmap_filter <= RC_GFX_MIPMAP_FILTER_MODE_LINEAR);
    RC_ASSERT(desc->max_anisotropy <= 1 || rc_gl_is_all_linear(desc));
}


// Set how the GL sampler name filters and wraps, as desc says.
static void rc_gl_set_filtering(GLuint name, const rc_gfx_sampler_desc *desc)
{
    uint32_t anisotropy = rc_min_u32(desc->max_anisotropy, rc_gl_the_backend.max_anisotropy);

    rc_glSamplerParameteri(name, GL_TEXTURE_WRAP_S, rc_gl_wrap(desc->address_mode_u));
    rc_glSamplerParameteri(name, GL_TEXTURE_WRAP_T, rc_gl_wrap(desc->address_mode_v));
    rc_glSamplerParameteri(name, GL_TEXTURE_WRAP_R, rc_gl_wrap(desc->address_mode_w));
    rc_glSamplerParameteri(name, GL_TEXTURE_MAG_FILTER, desc->mag_filter == RC_GFX_FILTER_MODE_LINEAR ? GL_LINEAR : GL_NEAREST);
    rc_glSamplerParameteri(name, GL_TEXTURE_MIN_FILTER, rc_gl_min_filter(desc->min_filter, desc->mipmap_filter));
    if (anisotropy > 1) {
        rc_glSamplerParameterf(name, GL_TEXTURE_MAX_ANISOTROPY_EXT, (GLfloat)anisotropy);
    }
}


// Set the levels of detail the GL sampler name uses, as desc says.
static void rc_gl_set_lod_clamps(GLuint name, const rc_gfx_sampler_desc *desc)
{
    float lod_max = desc->lod_max_clamp == 0.0f ? 32.0f : desc->lod_max_clamp;

    RC_ASSERT(desc->lod_min_clamp >= 0.0f && lod_max >= desc->lod_min_clamp);
    rc_glSamplerParameterf(name, GL_TEXTURE_MIN_LOD, desc->lod_min_clamp);
    rc_glSamplerParameterf(name, GL_TEXTURE_MAX_LOD, lod_max);
}


rc_gfx_sampler rc_gfx_sampler_make(const rc_gfx_sampler_desc *desc)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gfx_sampler_desc d = desc ? *desc : (rc_gfx_sampler_desc) {0};
    bool comparison = d.compare != RC_GFX_COMPARE_FUNCTION_NONE;
    GLuint name = 0;

    RC_ASSERT(b->initialised);
    rc_gl_check_sampler_desc(&d);
    rc_glGenSamplers(1, &name);
    rc_gl_set_filtering(name, &d);
    rc_gl_set_lod_clamps(name, &d);
    if (comparison) {
        rc_glSamplerParameteri(name, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        rc_glSamplerParameteri(name, GL_TEXTURE_COMPARE_FUNC, (GLint)rc_gl_compare_func(d.compare));
    }

    return rc_genpool_gl_sampler_add(&b->samplers, (rc_gl_sampler) {.name = name, .comparison = comparison}, &b->arena);
}


void rc_gfx_sampler_release(rc_gfx_sampler sampler)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_sampler s = rc_genpool_gl_sampler_get(&b->samplers, sampler);

    rc_glDeleteSamplers(1, &s.name);
    rc_genpool_gl_sampler_remove(&b->samplers, sampler);
}


// ---- the queue's writes ----

// True if layout describes size texels, row_size bytes a row, that lie within data_size bytes.
static bool rc_gl_layout_fits(rc_gfx_texel_copy_buffer_layout layout, rc_vec3i size, uint64_t row_size, uint32_t data_size)
{
    uint64_t rows = (uint64_t)size.y;
    uint64_t layers = (uint64_t)size.z;

    // Either may be left out where it makes no difference
    if (layout.bytes_per_row < row_size && (layout.bytes_per_row != 0 || rows > 1 || layers > 1)) {
        return false;
    }

    if (layout.rows_per_image < rows && (layout.rows_per_image != 0 || layers > 1)) {
        return false;
    }

    // Checked first, as what follows could overflow if a layer alone were bigger than the data
    uint64_t layer_size = (uint64_t)layout.bytes_per_row * layout.rows_per_image;

    if (layers > 1 && layer_size > data_size) {
        return false;
    }

    return layout.offset + layer_size * (layers - 1) + layout.bytes_per_row * (rows - 1) + row_size <= data_size;
}


// Check that size texels can be written to t at destination.
static void rc_gl_check_write(const rc_gl_texture *t, const rc_gfx_texel_copy_texture_info *destination, rc_vec3i size)
{
    RC_ASSERT(t->usage & RC_GFX_TEXTURE_USAGE_COPY_DST);
    RC_ASSERT(rc_gl_format_of(t->format).writable);
    RC_ASSERT(destination->mip_level < t->mip_level_count);

    rc_vec3i origin = destination->origin;
    rc_vec3i mip = rc_gl_mip_size(t, destination->mip_level);
    bool whole = size.x == mip.x && size.y == mip.y;

    RC_ASSERT(origin.x >= 0 && origin.y >= 0 && origin.z >= 0);
    RC_ASSERT(size.x > 0 && size.y > 0 && size.z > 0);
    RC_ASSERT(size.x <= mip.x - origin.x && size.y <= mip.y - origin.y && size.z <= mip.z - origin.z);

    // Each layer of depth is written whole
    RC_ASSERT(whole || !rc_gl_is_depth_format(t->format));
}


void rc_gfx_queue_write_texture(rc_gfx_texel_copy_texture_info destination, rc_view_bytes data,
                                rc_gfx_texel_copy_buffer_layout layout, rc_vec3i size)
{
    rc_gl_texture *t = rc_genpool_gl_texture_at(&rc_gl_the_backend.textures, destination.texture);
    rc_gl_format f = rc_gl_format_of(t->format);
    rc_vec3i extent = {.x = size.x, .y = size.y ? size.y : 1, .z = size.z ? size.z : 1};
    uint32_t row_size = (uint32_t)extent.x * f.texel_size;
    uint32_t level = destination.mip_level;

    rc_gl_check_write(t, &destination, extent);
    RC_ASSERT(data.data && rc_gl_layout_fits(layout, extent, row_size, data.num));

    // Command buffers replay at submit, so those submitted before this saw the old texels, and
    // those after see the new
    bool whole = rc_vec3i_is_equal(extent, rc_gl_mip_size(t, level));
    rc_gl_encoding encoding = rc_gl_encoding_for_writing(t, level, whole);
    rc_gl_region region = {
        .origin = {.x = destination.origin.x, .y = destination.origin.y},
        .size = {.x = extent.x, .y = extent.y}
    };

    for (uint32_t i = 0; i < (uint32_t)extent.z; i++) {
        size_t start = layout.offset + (size_t)i * layout.rows_per_image * layout.bytes_per_row;

        // One row's stride makes no difference, so it counts as packed
        rc_gl_texels texels = {.data = data.data + start, .stride = extent.y > 1 ? layout.bytes_per_row : row_size};

        rc_gl_write_texels(rc_gl_image_of(t, encoding, level, (uint32_t)destination.origin.z + i), f, region, texels);
    }
}
