// texture.c
//
// The OpenGL ES 3.0 backend's textures, their views and contents, samplers, and the queue's writes
// to textures. backend.h says how the backend fits together.

#include "gfx/gl/backend.h"

// About how many bytes a texture is written at a time, where its texels are not written straight
// from the caller's memory.
#define RC_GL_TEXEL_BLOCK 65536u

// ---- GL textures ----

GLuint rc_gl_make_texture(GLenum internal_format, rc_vec2i size, uint32_t levels)
{
    GLuint texture = 0;

    rc_glGenTextures(1, &texture);
    rc_glBindTexture(GL_TEXTURE_2D, texture);
    rc_glTexStorage2D(GL_TEXTURE_2D, (GLsizei)levels, internal_format, size.x, size.y);

    // For shaders that read it without a sampler: integers and 32-bit floats read as zeros with
    // any other filter, GL's default included
    rc_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    rc_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    rc_glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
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

// Part of a texture.
typedef struct rc_gl_region {
    rc_vec2i origin;
    rc_vec2i size;
} rc_gl_region;

// Write region of the GL texture bound to GL_TEXTURE_2D, of format f, from texels packed with no
// gaps between its rows.
static void rc_gl_write_packed(rc_gl_format f, rc_gl_region region, const uint8_t *texels)
{
    rc_vec2i origin = region.origin;

    rc_glTexSubImage2D(GL_TEXTURE_2D, 0, origin.x, origin.y, region.size.x, region.size.y, f.format, f.type, texels);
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


// Write region of the GL texture bound to GL_TEXTURE_2D, of format f, from texels, a block of rows
// at a time, each packed in scratch memory first (or left as zeros, if texels has no data).
static void rc_gl_write_in_blocks(rc_gl_format f, rc_gl_region region, rc_gl_texels texels)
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

        rc_gl_write_packed(f, part, block);
    }
}


// Write region of the GL texture name, of format f, from texels.
static void rc_gl_write_texels(GLuint name, rc_gl_format f, rc_gl_region region, rc_gl_texels texels)
{
    uint32_t row_size = (uint32_t)region.size.x * f.texel_size;
    bool packed = texels.data && texels.stride == row_size;

    rc_glBindTexture(GL_TEXTURE_2D, name);
    if (packed && !f.bgra) {
        rc_gl_write_packed(f, region, texels.data);
    }
    else {
        rc_gl_write_in_blocks(f, region, texels);
    }

    rc_glBindTexture(GL_TEXTURE_2D, 0);
}


// ---- contents ----

// The bit in a texture's holders for encoding.
static uint8_t rc_gl_holder_bit(rc_gl_encoding encoding)
{
    return (uint8_t)(1u << encoding);
}


rc_gl_encoding rc_gl_holder_of(const rc_gl_texture *t)
{
    rc_gl_encoding own = rc_gl_encoding_of(t->format);
    rc_gl_encoding other = own == RC_GL_ENCODING_PLAIN ? RC_GL_ENCODING_SRGB : RC_GL_ENCODING_PLAIN;

    RC_ASSERT(t->holders != 0);
    return (t->holders & rc_gl_holder_bit(own)) ? own : other;
}


// t's GL texture for encoding, made if it is new.
static GLuint rc_gl_name_for(rc_gl_texture *t, rc_gl_encoding encoding)
{
    if (!t->storage.names[encoding]) {
        uint8_t format = encoding == rc_gl_encoding_of(t->format) ? t->format : t->twin;

        t->storage.names[encoding] = rc_gl_make_texture(rc_gl_format_of(format).internal_format, t->size, t->mip_level_count);
    }

    return t->storage.names[encoding];
}


// Give t's GL texture for encoding the contents too, from the one holding them.
static void rc_gl_copy_contents(rc_gl_texture *t, rc_gl_encoding encoding)
{
    rc_gl_encoding holder = rc_gl_holder_of(t);
    rc_gl_conversion conversion = {
        .srgb_source = holder == RC_GL_ENCODING_SRGB,
        .srgb_target = encoding == RC_GL_ENCODING_SRGB
    };

    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, rc_gl_framebuffer_for(rc_gl_name_for(t, encoding), 0));
    rc_gl_convert(t->storage.names[holder], t->size, conversion);
    t->holders |= rc_gl_holder_bit(encoding);
}


// Give t's GL texture for encoding zeros, as t's contents are undefined.
static void rc_gl_fill_texture_with_zeros(rc_gl_texture *t, rc_gl_encoding encoding)
{
    rc_gl_region whole = {.size = t->size};

    rc_gl_write_texels(rc_gl_name_for(t, encoding), rc_gl_format_of(t->format), whole, (rc_gl_texels) {0});
    t->holders = rc_gl_holder_bit(encoding);
}


// Give t's GL texture for encoding the contents, if it doesn't have them, which are zeros if
// nothing has defined them.
static void rc_gl_have_contents(rc_gl_texture *t, rc_gl_encoding encoding)
{
    if (t->holders == 0) {
        rc_gl_fill_texture_with_zeros(t, encoding);
    }
    else if (!(t->holders & rc_gl_holder_bit(encoding))) {
        rc_gl_copy_contents(t, encoding);
    }
}


GLuint rc_gl_texture_for_drawing(rc_gfx_texture texture, uint8_t view_format, bool keep)
{
    rc_gl_texture *t = rc_genpool_gl_texture_at(&rc_gl_the_backend.textures, texture);
    rc_gl_encoding encoding = rc_gl_encoding_of(view_format);

    if (keep) {
        rc_gl_have_contents(t, encoding);
    }

    t->holders = rc_gl_holder_bit(encoding);
    return rc_gl_name_for(t, encoding);
}


GLuint rc_gl_texture_for_reading(rc_gfx_texture texture, uint8_t view_format)
{
    rc_gl_texture *t = rc_genpool_gl_texture_at(&rc_gl_the_backend.textures, texture);
    rc_gl_encoding encoding = rc_gl_encoding_of(view_format);

    rc_gl_have_contents(t, encoding);
    return rc_gl_name_for(t, encoding);
}


// The GL texture of t to write part or all (whole) of, which holds the contents from then on. A
// write of part of it keeps the rest.
static GLuint rc_gl_texture_for_writing(rc_gl_texture *t, bool whole)
{
    // Texels are bytes to a write, so it goes to whichever GL texture has the rest
    rc_gl_encoding encoding = t->holders ? rc_gl_holder_of(t) : rc_gl_encoding_of(t->format);

    if (!whole) {
        rc_gl_have_contents(t, encoding);
    }

    t->holders = rc_gl_holder_bit(encoding);
    return rc_gl_name_for(t, encoding);
}


// ---- textures ----

// Check that desc describes a texture we can make: 2D ones, of one mip and one layer, so far.
static void rc_gl_check_texture_desc(const rc_gfx_texture_desc *desc)
{
    uint8_t binding = desc->texture_binding_view_dimension;

    RC_ASSERT(desc->dimension == RC_GFX_TEXTURE_DIMENSION_NONE || desc->dimension == RC_GFX_TEXTURE_DIMENSION_2D);
    RC_ASSERT(binding == RC_GFX_TEXTURE_VIEW_DIMENSION_NONE || binding == RC_GFX_TEXTURE_VIEW_DIMENSION_2D);
    RC_ASSERT(desc->size.x > 0 && desc->size.x <= RC_GL_MAX_TEXTURE_SIZE);
    RC_ASSERT(desc->size.y >= 0 && desc->size.y <= RC_GL_MAX_TEXTURE_SIZE);
    RC_ASSERT(desc->size.z >= 0 && desc->size.z <= 1);
    RC_ASSERT(desc->mip_level_count <= 1);
    RC_ASSERT(rc_gl_format_of(desc->format).texel_size > 0);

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
        .size = {.x = desc->size.x, .y = rc_max_i32(desc->size.y, 1)},
        .mip_level_count = 1,
        .usage = desc->usage,
        .format = desc->format,
        .twin = rc_gl_twin_among(desc->format, desc->view_formats)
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


// Check that desc is a view of the one mip and layer textures have so far.
static void rc_gl_check_view_desc(const rc_gfx_texture_view_desc *desc)
{
    RC_ASSERT(desc->dimension == RC_GFX_TEXTURE_VIEW_DIMENSION_NONE || desc->dimension == RC_GFX_TEXTURE_VIEW_DIMENSION_2D);
    RC_ASSERT(desc->base_mip_level == 0 && desc->mip_level_count <= 1);
    RC_ASSERT(desc->base_array_layer == 0 && desc->array_layer_count <= 1);
}


rc_gfx_texture_view rc_gfx_texture_view_make(rc_gfx_texture texture, const rc_gfx_texture_view_desc *desc)
{
    rc_gl_texture t = rc_genpool_gl_texture_get(&rc_gl_the_backend.textures, texture);
    rc_gfx_texture_view_desc d = desc ? *desc : (rc_gfx_texture_view_desc) {0};
    uint8_t format = d.format ? d.format : t.format;

    RC_ASSERT(rc_gl_is_view_format_of(format, &t));
    rc_gl_check_view_desc(&d);
    return (rc_gfx_texture_view) {
        .texture = texture,
        .format = format,
        .dimension = RC_GFX_TEXTURE_VIEW_DIMENSION_2D,
        .mip_level_count = 1,
        .array_layer_count = 1
    };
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
static bool rc_gl_layout_fits(rc_gfx_texel_copy_buffer_layout layout, rc_vec2i size, uint64_t row_size, uint32_t data_size)
{
    uint32_t rows = (uint32_t)size.y;

    // Either may be left out where it makes no difference
    if (layout.bytes_per_row < row_size && (layout.bytes_per_row != 0 || rows > 1)) {
        return false;
    }

    if (layout.rows_per_image != 0 && layout.rows_per_image < rows) {
        return false;
    }

    return layout.offset + (uint64_t)layout.bytes_per_row * (rows - 1) + row_size <= data_size;
}


// Check that size texels can be written to t at destination.
static void rc_gl_check_write(const rc_gl_texture *t, const rc_gfx_texel_copy_texture_info *destination, rc_vec3i size)
{
    rc_vec3i origin = destination->origin;
    bool whole = size.x == t->size.x && size.y == t->size.y;

    RC_ASSERT(t->usage & RC_GFX_TEXTURE_USAGE_COPY_DST);
    RC_ASSERT(rc_gl_format_of(t->format).writable);
    RC_ASSERT(destination->mip_level < t->mip_level_count);
    RC_ASSERT(origin.x >= 0 && origin.y >= 0 && origin.z == 0);
    RC_ASSERT(size.x > 0 && size.y > 0 && size.z == 1);
    RC_ASSERT(size.x <= t->size.x - origin.x && size.y <= t->size.y - origin.y);

    // As in WebGPU, depth only a whole mip at a time
    RC_ASSERT(whole || !rc_gl_is_depth_format(t->format));
}


void rc_gfx_queue_write_texture(rc_gfx_texel_copy_texture_info destination, rc_view_bytes data,
                                rc_gfx_texel_copy_buffer_layout layout, rc_vec3i size)
{
    rc_gl_texture *t = rc_genpool_gl_texture_at(&rc_gl_the_backend.textures, destination.texture);
    rc_gl_format f = rc_gl_format_of(t->format);
    rc_vec3i extent = {.x = size.x, .y = size.y ? size.y : 1, .z = size.z ? size.z : 1};

    rc_gl_check_write(t, &destination, extent);

    rc_gl_region region = {
        .origin = {.x = destination.origin.x, .y = destination.origin.y},
        .size = {.x = extent.x, .y = extent.y}
    };
    uint32_t row_size = (uint32_t)extent.x * f.texel_size;
    bool whole = rc_vec2i_is_equal(region.size, t->size);

    RC_ASSERT(data.data && rc_gl_layout_fits(layout, region.size, row_size, data.num));

    // One row's stride makes no difference, so it counts as packed
    rc_gl_texels texels = {.data = data.data + layout.offset, .stride = extent.y > 1 ? layout.bytes_per_row : row_size};

    // Command buffers replay at submit, so those submitted before this saw the old texels, and
    // those after see the new
    rc_gl_write_texels(rc_gl_texture_for_writing(t, whole), f, region, texels);
}
