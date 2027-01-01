// format.c
//
// The OpenGL ES 3.0 backend's table of formats: what each of WebGPU's is in GL, and what can be
// done with it; and the checks made against it. backend.h says what each field means.

#include "gfx/gl/backend.h"
#include "richc/print.h"

// The formats, by rc_gfx_texture_format. BGRA is held as RGBA, as ES 3.0 and WebGL2 have no BGRA
// that can be drawn to: only copies to and from memory see the order of the bytes, and swap it.
static const rc_gl_format rc_gl_format_table[] = {
    [RC_GFX_TEXTURE_FORMAT_R8_UNORM] = {
        .internal_format = GL_R8, .format = GL_RED, .type = GL_UNSIGNED_BYTE,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 1, .channels = 1,
        .drawing = RC_GL_DRAWING_ALWAYS, .filterable = true, .blendable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_R8_SNORM] = {
        .internal_format = GL_R8_SNORM, .format = GL_RED, .type = GL_BYTE,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 1, .channels = 1,
        .filterable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_R8_UINT] = {
        .internal_format = GL_R8UI, .format = GL_RED_INTEGER, .type = GL_UNSIGNED_BYTE,
        .sample_type = RC_SHADER_SAMPLE_UINT, .texel_size = 1, .channels = 1,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_R8_SINT] = {
        .internal_format = GL_R8I, .format = GL_RED_INTEGER, .type = GL_BYTE,
        .sample_type = RC_SHADER_SAMPLE_SINT, .texel_size = 1, .channels = 1,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_R16_UINT] = {
        .internal_format = GL_R16UI, .format = GL_RED_INTEGER, .type = GL_UNSIGNED_SHORT,
        .sample_type = RC_SHADER_SAMPLE_UINT, .texel_size = 2, .channels = 1,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_R16_SINT] = {
        .internal_format = GL_R16I, .format = GL_RED_INTEGER, .type = GL_SHORT,
        .sample_type = RC_SHADER_SAMPLE_SINT, .texel_size = 2, .channels = 1,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_R16_FLOAT] = {
        .internal_format = GL_R16F, .format = GL_RED, .type = GL_HALF_FLOAT,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 2, .channels = 1,
        .drawing = RC_GL_DRAWING_HALF_FLOAT, .filterable = true, .blendable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG8_UNORM] = {
        .internal_format = GL_RG8, .format = GL_RG, .type = GL_UNSIGNED_BYTE,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 2, .channels = 2,
        .drawing = RC_GL_DRAWING_ALWAYS, .filterable = true, .blendable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG8_SNORM] = {
        .internal_format = GL_RG8_SNORM, .format = GL_RG, .type = GL_BYTE,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 2, .channels = 2,
        .filterable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG8_UINT] = {
        .internal_format = GL_RG8UI, .format = GL_RG_INTEGER, .type = GL_UNSIGNED_BYTE,
        .sample_type = RC_SHADER_SAMPLE_UINT, .texel_size = 2, .channels = 2,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG8_SINT] = {
        .internal_format = GL_RG8I, .format = GL_RG_INTEGER, .type = GL_BYTE,
        .sample_type = RC_SHADER_SAMPLE_SINT, .texel_size = 2, .channels = 2,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_R32_UINT] = {
        .internal_format = GL_R32UI, .format = GL_RED_INTEGER, .type = GL_UNSIGNED_INT,
        .sample_type = RC_SHADER_SAMPLE_UINT, .texel_size = 4, .channels = 1,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_R32_SINT] = {
        .internal_format = GL_R32I, .format = GL_RED_INTEGER, .type = GL_INT,
        .sample_type = RC_SHADER_SAMPLE_SINT, .texel_size = 4, .channels = 1,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_R32_FLOAT] = {
        .internal_format = GL_R32F, .format = GL_RED, .type = GL_FLOAT,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 4, .channels = 1,
        .drawing = RC_GL_DRAWING_FLOAT, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG16_UINT] = {
        .internal_format = GL_RG16UI, .format = GL_RG_INTEGER, .type = GL_UNSIGNED_SHORT,
        .sample_type = RC_SHADER_SAMPLE_UINT, .texel_size = 4, .channels = 2,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG16_SINT] = {
        .internal_format = GL_RG16I, .format = GL_RG_INTEGER, .type = GL_SHORT,
        .sample_type = RC_SHADER_SAMPLE_SINT, .texel_size = 4, .channels = 2,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG16_FLOAT] = {
        .internal_format = GL_RG16F, .format = GL_RG, .type = GL_HALF_FLOAT,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 4, .channels = 2,
        .drawing = RC_GL_DRAWING_HALF_FLOAT, .filterable = true, .blendable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM] = {
        .internal_format = GL_RGBA8, .format = GL_RGBA, .type = GL_UNSIGNED_BYTE,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 4, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .filterable = true, .blendable = true, .writable = true,
        .twin = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB] = {
        .internal_format = GL_SRGB8_ALPHA8, .format = GL_RGBA, .type = GL_UNSIGNED_BYTE,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 4, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .filterable = true, .blendable = true, .writable = true,
        .twin = RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA8_SNORM] = {
        .internal_format = GL_RGBA8_SNORM, .format = GL_RGBA, .type = GL_BYTE,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 4, .channels = 4,
        .filterable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA8_UINT] = {
        .internal_format = GL_RGBA8UI, .format = GL_RGBA_INTEGER, .type = GL_UNSIGNED_BYTE,
        .sample_type = RC_SHADER_SAMPLE_UINT, .texel_size = 4, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA8_SINT] = {
        .internal_format = GL_RGBA8I, .format = GL_RGBA_INTEGER, .type = GL_BYTE,
        .sample_type = RC_SHADER_SAMPLE_SINT, .texel_size = 4, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM] = {
        .internal_format = GL_RGBA8, .format = GL_RGBA, .type = GL_UNSIGNED_BYTE,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 4, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .filterable = true, .blendable = true, .writable = true, .bgra = true,
        .twin = RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB
    },
    [RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB] = {
        .internal_format = GL_SRGB8_ALPHA8, .format = GL_RGBA, .type = GL_UNSIGNED_BYTE,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 4, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .filterable = true, .blendable = true, .writable = true, .bgra = true,
        .twin = RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM
    },
    [RC_GFX_TEXTURE_FORMAT_RGB9E5_UFLOAT] = {
        .internal_format = GL_RGB9_E5, .format = GL_RGB, .type = GL_UNSIGNED_INT_5_9_9_9_REV,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 4, .channels = 3,
        .filterable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGB10A2_UINT] = {
        .internal_format = GL_RGB10_A2UI, .format = GL_RGBA_INTEGER, .type = GL_UNSIGNED_INT_2_10_10_10_REV,
        .sample_type = RC_SHADER_SAMPLE_UINT, .texel_size = 4, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGB10A2_UNORM] = {
        .internal_format = GL_RGB10_A2, .format = GL_RGBA, .type = GL_UNSIGNED_INT_2_10_10_10_REV,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 4, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .filterable = true, .blendable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG11B10_UFLOAT] = {
        .internal_format = GL_R11F_G11F_B10F, .format = GL_RGB, .type = GL_UNSIGNED_INT_10F_11F_11F_REV,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 4, .channels = 3,
        .filterable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG32_UINT] = {
        .internal_format = GL_RG32UI, .format = GL_RG_INTEGER, .type = GL_UNSIGNED_INT,
        .sample_type = RC_SHADER_SAMPLE_UINT, .texel_size = 8, .channels = 2,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG32_SINT] = {
        .internal_format = GL_RG32I, .format = GL_RG_INTEGER, .type = GL_INT,
        .sample_type = RC_SHADER_SAMPLE_SINT, .texel_size = 8, .channels = 2,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RG32_FLOAT] = {
        .internal_format = GL_RG32F, .format = GL_RG, .type = GL_FLOAT,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 8, .channels = 2,
        .drawing = RC_GL_DRAWING_FLOAT, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA16_UINT] = {
        .internal_format = GL_RGBA16UI, .format = GL_RGBA_INTEGER, .type = GL_UNSIGNED_SHORT,
        .sample_type = RC_SHADER_SAMPLE_UINT, .texel_size = 8, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA16_SINT] = {
        .internal_format = GL_RGBA16I, .format = GL_RGBA_INTEGER, .type = GL_SHORT,
        .sample_type = RC_SHADER_SAMPLE_SINT, .texel_size = 8, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT] = {
        .internal_format = GL_RGBA16F, .format = GL_RGBA, .type = GL_HALF_FLOAT,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 8, .channels = 4,
        .drawing = RC_GL_DRAWING_HALF_FLOAT, .filterable = true, .blendable = true, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA32_UINT] = {
        .internal_format = GL_RGBA32UI, .format = GL_RGBA_INTEGER, .type = GL_UNSIGNED_INT,
        .sample_type = RC_SHADER_SAMPLE_UINT, .texel_size = 16, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA32_SINT] = {
        .internal_format = GL_RGBA32I, .format = GL_RGBA_INTEGER, .type = GL_INT,
        .sample_type = RC_SHADER_SAMPLE_SINT, .texel_size = 16, .channels = 4,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_RGBA32_FLOAT] = {
        .internal_format = GL_RGBA32F, .format = GL_RGBA, .type = GL_FLOAT,
        .sample_type = RC_SHADER_SAMPLE_FLOAT, .texel_size = 16, .channels = 4,
        .drawing = RC_GL_DRAWING_FLOAT, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_DEPTH16_UNORM] = {
        .internal_format = GL_DEPTH_COMPONENT16, .format = GL_DEPTH_COMPONENT, .type = GL_UNSIGNED_SHORT,
        .sample_type = RC_SHADER_SAMPLE_DEPTH, .texel_size = 2, .channels = 1,
        .drawing = RC_GL_DRAWING_ALWAYS, .writable = true
    },
    [RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS] = {
        .internal_format = GL_DEPTH_COMPONENT24, .format = GL_DEPTH_COMPONENT, .type = GL_UNSIGNED_INT,
        .sample_type = RC_SHADER_SAMPLE_DEPTH, .texel_size = 4, .channels = 1,
        .drawing = RC_GL_DRAWING_ALWAYS
    },
    [RC_GFX_TEXTURE_FORMAT_DEPTH32_FLOAT] = {
        .internal_format = GL_DEPTH_COMPONENT32F, .format = GL_DEPTH_COMPONENT, .type = GL_FLOAT,
        .sample_type = RC_SHADER_SAMPLE_DEPTH, .texel_size = 4, .channels = 1,
        .drawing = RC_GL_DRAWING_ALWAYS
    }
};


rc_gl_format rc_gl_format_of(uint8_t format)
{
    RC_ASSERT(format != RC_GFX_TEXTURE_FORMAT_NONE && format < RC_COUNT(rc_gl_format_table));
    return rc_gl_format_table[format];
}


void rc_gl_check_drawable(uint8_t format, rc_str where)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_drawing drawing = (rc_gl_drawing)rc_gl_format_of(format).drawing;
    bool half_float = drawing == RC_GL_DRAWING_HALF_FLOAT && b->draws_half_floats;
    bool drawable = drawing == RC_GL_DRAWING_ALWAYS || b->draws_floats || half_float;

    // WebGPU can't draw to it at all
    RC_ASSERT(drawing != RC_GL_DRAWING_NONE);
    if (!drawable) {
        rc_arena scratch = b->arena;
        rc_mstr message = rc_mstr_from_str(where, 128, &scratch);

        rc_mstr_append(&message, RC_STR(": this GPU can't draw to floats (no EXT_color_buffer_float)\n"), &scratch);
        rc_print_err(message.view);
    }

    RC_ASSERT(drawable);
}


uint8_t rc_gl_twin_among(uint8_t format, const uint8_t view_formats[RC_GFX_MAX_VIEW_FORMATS])
{
    uint8_t twin = RC_GFX_TEXTURE_FORMAT_NONE;
    bool ended = false;

    for (uint32_t i = 0; i < RC_GFX_MAX_VIEW_FORMATS; i++) {
        uint8_t view_format = view_formats[i];

        ended = ended || view_format == RC_GFX_TEXTURE_FORMAT_NONE;
        if (ended) {
            RC_ASSERT(view_format == RC_GFX_TEXTURE_FORMAT_NONE);
            continue;
        }

        RC_ASSERT(view_format == format || view_format == rc_gl_format_of(format).twin);
        twin = view_format == format ? twin : view_format;
    }

    return twin;
}
