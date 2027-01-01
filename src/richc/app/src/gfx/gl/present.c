// present.c
//
// The OpenGL ES 3.0 backend's conversion draws, which copy one texture to another converting its
// colours, and its present: the surface's texture shown in the window, flipped so row 0 is at the
// top, as WebGPU's canvas shows it, and in the window's colour space.
//
// A conversion draw is a triangle covering the target, whose fragment shader fetches the source's
// texel, converts it, and writes it (backend.h, rc_gl_conversion). It copies a texture's contents
// between its GL texture and its twin's (rc_gl_storage), as ES 3.0 can't view a texture as another
// format, and keeps every byte: sRGB textures decode exactly when read, and the shader's encoding
// rounds back to the same bytes (measured on Mesa, and in Chrome on the GPU and SwiftShader,
// PLAN.md).
//
// Presenting blits a plain 8-bit surface whose colours need no converting: srgb shown as srgb, or
// display-p3 as display-p3, then sets the window's alpha to 1 if the surface is opaque. Anything
// else is a conversion draw. A surface drawn through an sRGB
// view can't be blitted: a blit from its sRGB GL texture decodes, so would show linear values as if
// they were sRGB, too dark, and the window's framebuffer can't portably be sRGB in a browser. Nor
// can an RGBA16_FLOAT one, which a blit can't copy to the window's 8 bits.

#include "gfx/present.h"

#include "gfx/gl/backend.h"

// The conversion programs' vertex shader: a triangle covering the target, (-1, -1), (3, -1) and
// (-1, 3), from the vertex index alone, with no vertex buffers.
static const char rc_gl_conversion_vertex[] =
    "#version 300 es\n"
    "void main()\n"
    "{\n"
    "    vec2 corner = vec2(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID & 2) * 2 - 1));\n"
    "    gl_Position = vec4(corner, 0.0, 1.0);\n"
    "}\n";

// Their fragment shader, after a #version line and a define for each of rc_gl_conversion's fields
// (SPACE for color_space, 0 to 3 in rc_gfx_color_space's order). sRGB's transfer function is
// extended to negative values by symmetry, as CSS's is, for RGBA16_FLOAT's values outside the
// gamut. The matrices are linear display-p3 to linear srgb and back (CSS Color 4), given by rows,
// so they multiply a row vector. Alpha is linear in every space.
static const char rc_gl_conversion_fragment[] =
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D source;\n"
    "out vec4 colour;\n"
    "#define LINEAR_SPACE (SPACE == 1 || SPACE == 3)\n"
    "#define P3_SPACE (SPACE >= 2)\n"
    "#define CONVERTS (LINEAR_SPACE || P3_SPACE != TARGET_P3)\n"
    "const mat3 P3_TO_SRGB = mat3(1.224940176, -0.224940176, 0.0,\n"
    "                             -0.042056955, 1.042056955, 0.0,\n"
    "                             -0.019637555, -0.078636046, 1.098273600);\n"
    "const mat3 SRGB_TO_P3 = mat3(0.822461969, 0.177538031, 0.0,\n"
    "                             0.033194199, 0.966805801, 0.0,\n"
    "                             0.017082631, 0.072397441, 0.910519929);\n"
    "vec3 encode(vec3 linear)\n"
    "{\n"
    "    vec3 size = abs(linear);\n"
    "    vec3 low = size * 12.92;\n"
    "    vec3 high = 1.055 * pow(size, vec3(1.0 / 2.4)) - 0.055;\n"
    "    return sign(linear) * mix(high, low, lessThanEqual(size, vec3(0.0031308)));\n"
    "}\n"
    "vec3 decode(vec3 encoded)\n"
    "{\n"
    "    vec3 size = abs(encoded);\n"
    "    vec3 low = size / 12.92;\n"
    "    vec3 high = pow((size + 0.055) / 1.055, vec3(2.4));\n"
    "    return sign(encoded) * mix(high, low, lessThanEqual(size, vec3(0.04045)));\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    ivec2 texel = ivec2(gl_FragCoord.xy);\n"
    "#if FLIP\n"
    "    texel.y = textureSize(source, 0).y - 1 - texel.y;\n"
    "#endif\n"
    "    vec4 value = texelFetch(source, texel, 0);\n"
    "#if SRGB_SOURCE\n"
    "    value.rgb = encode(value.rgb);\n"
    "#endif\n"
    "#if CONVERTS\n"
    "#if PREMULTIPLIED\n"
    "    value.rgb = value.a > 0.0 ? value.rgb / value.a : vec3(0.0);\n"
    "#endif\n"
    "#if LINEAR_SPACE\n"
    "    vec3 linear = value.rgb;\n"
    "#else\n"
    "    vec3 linear = decode(value.rgb);\n"
    "#endif\n"
    "#if P3_SPACE && !TARGET_P3\n"
    "    linear = linear * P3_TO_SRGB;\n"
    "#elif !P3_SPACE && TARGET_P3\n"
    "    linear = linear * SRGB_TO_P3;\n"
    "#endif\n"
    "    value.rgb = encode(clamp(linear, 0.0, 1.0));\n"
    "#if PREMULTIPLIED\n"
    "    value.rgb *= value.a;\n"
    "#endif\n"
    "#endif\n"
    "#if OPAQUE\n"
    "    value.a = 1.0;\n"
    "#endif\n"
    "#if SRGB_TARGET\n"
    "    value.rgb = decode(value.rgb);\n"
    "#endif\n"
    "    colour = value;\n"
    "}\n";


// conversion's place among the RC_GL_CONVERSIONS: a bit for each bool, two for the colour space.
static uint32_t rc_gl_conversion_index(rc_gl_conversion c)
{
    uint32_t index = (uint32_t)c.srgb_source | (uint32_t)c.srgb_target << 1 | (uint32_t)c.color_space << 2;

    index |= (uint32_t)c.target_p3 << 4 | (uint32_t)c.premultiplied << 5 | (uint32_t)c.opaque << 6;
    return index | (uint32_t)c.flip << 7;
}


// Append "#define name value" and a newline to defines.
static void rc_gl_append_define(rc_mstr *defines, rc_str name, uint32_t value, rc_arena *arena)
{
    rc_mstr_append(defines, RC_STR("#define "), arena);
    rc_mstr_append(defines, name, arena);
    rc_mstr_append_char(defines, ' ', arena);
    rc_mstr_append_u32(defines, value, arena);
    rc_mstr_append_char(defines, '\n', arena);
}


// A new program for conversion. Its sampler is left at texture unit 0.
static GLuint rc_gl_make_conversion_program(rc_gl_conversion c)
{
    rc_arena scratch = rc_gl_the_backend.arena;
    rc_mstr fragment = rc_mstr_from_str(RC_STR("#version 300 es\n"), 4096, &scratch);

    rc_gl_append_define(&fragment, RC_STR("SRGB_SOURCE"), c.srgb_source, &scratch);
    rc_gl_append_define(&fragment, RC_STR("SRGB_TARGET"), c.srgb_target, &scratch);
    rc_gl_append_define(&fragment, RC_STR("SPACE"), c.color_space, &scratch);
    rc_gl_append_define(&fragment, RC_STR("TARGET_P3"), c.target_p3, &scratch);
    rc_gl_append_define(&fragment, RC_STR("PREMULTIPLIED"), c.premultiplied, &scratch);
    rc_gl_append_define(&fragment, RC_STR("OPAQUE"), c.opaque, &scratch);
    rc_gl_append_define(&fragment, RC_STR("FLIP"), c.flip, &scratch);
    rc_mstr_append(&fragment, rc_str_from_ptr(rc_gl_conversion_fragment, sizeof(rc_gl_conversion_fragment) - 1), &scratch);

    rc_str vertex = rc_str_from_ptr(rc_gl_conversion_vertex, sizeof(rc_gl_conversion_vertex) - 1);

    return rc_gl_program_make(vertex, fragment.view, RC_STR("rc_gl_convert"));
}


// The program for conversion, made the first time.
static GLuint rc_gl_conversion_program(rc_gl_conversion conversion)
{
    GLuint *program = &rc_gl_the_backend.conversion_programs[rc_gl_conversion_index(conversion)];

    if (!*program) {
        *program = rc_gl_make_conversion_program(conversion);
    }

    return *program;
}


void rc_gl_convert(GLuint source, uint32_t level, rc_vec2i size, rc_gl_conversion conversion)
{
    RC_ASSERT(conversion.color_space <= RC_GFX_COLOR_SPACE_DISPLAY_P3_LINEAR);

    // A draw sets the state it needs itself, so what this leaves set does no harm
    rc_glDisable(GL_BLEND);
    rc_glDisable(GL_SCISSOR_TEST);
    rc_glDisable(GL_CULL_FACE);
    rc_glDisable(GL_DEPTH_TEST);
    rc_glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    rc_glViewport(0, 0, size.x, size.y);
    rc_glUseProgram(rc_gl_conversion_program(conversion));
    rc_glBindVertexArray(0);
    rc_glActiveTexture(GL_TEXTURE0);
    rc_glBindTexture(GL_TEXTURE_2D, source);
    rc_gl_show_levels(GL_TEXTURE_2D, level, 1);
    rc_glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 1);
    rc_glBindTexture(GL_TEXTURE_2D, 0);
}


// ---- presenting ----

// The conversion that shows the surface's texture t in the window.
static rc_gl_conversion rc_gl_window_conversion(const rc_gl_surface *s, const rc_gl_texture *t)
{
    return (rc_gl_conversion) {
        .srgb_source = rc_gl_holder_of(t, 0) == RC_GL_ENCODING_SRGB,
        .color_space = s->color_space,
        .target_p3 = s->window_p3,
        .premultiplied = s->alpha_mode == RC_GFX_ALPHA_MODE_PREMULTIPLIED,
        .opaque = s->alpha_mode == RC_GFX_ALPHA_MODE_OPAQUE,
        .flip = true
    };
}


// Whether showing a texture of format as c says needs a conversion draw, or a blit can copy it as
// it is: its colours need no converting, and its GL texture holds them as 8 bits that aren't sRGB.
static bool rc_gl_needs_drawing(rc_gl_conversion c, uint8_t format)
{
    bool converts = rc_gl_is_linear_space(c.color_space) || rc_gl_is_p3_space(c.color_space) != c.target_p3;

    return converts || c.srgb_source || format == RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT;
}


// Copy the GL texture source, of size pixels, to the window with a blit, alpha and all.
static void rc_gl_blit_to_window(GLuint source, rc_vec2i size)
{
    rc_glBindFramebuffer(GL_READ_FRAMEBUFFER, rc_gl_framebuffer_for(rc_gl_only_image(source), (rc_gl_image) {0}));
    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, rc_gl_the_backend.window_framebuffer);
    rc_glDisable(GL_SCISSOR_TEST);
    rc_glBlitFramebuffer(0, 0, size.x, size.y, 0, size.y, size.x, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}


// Set the window's alpha to 1, leaving its colours, so an opaque surface shows as opaque on a page
// (the canvas has alpha, for premultiplied surfaces).
static void rc_gl_make_window_opaque(void)
{
    GLfloat one[4] = {0.0f, 0.0f, 0.0f, 1.0f};

    rc_glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    rc_glClearBufferfv(GL_COLOR, 0, one);
    rc_glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}


// Let GL drop the contents of the GL texture source, which the next frame does not see. It is
// bound for drawing to do it, in place of the window: NVIDIA's driver, invalidating a framebuffer
// bound for reading, drops work still to be done in the one bound for drawing (measured: the clear
// that makes the window opaque, and the conversion draw that showed the surface).
static void rc_gl_discard(GLuint source)
{
    GLenum attachment = GL_COLOR_ATTACHMENT0;

    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, rc_gl_framebuffer_for(rc_gl_only_image(source), (rc_gl_image) {0}));
    rc_glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &attachment);
}


// Show the surface's texture t in the window, as its colour space and alpha mode say, then let its
// contents go.
static void rc_gl_show_in_window(const rc_gl_surface *s, const rc_gl_texture *t)
{
    GLuint source = t->storage.names[rc_gl_holder_of(t, 0)];
    rc_vec2i size = rc_vec2i_make(t->size.x, t->size.y);
    rc_gl_conversion conversion = rc_gl_window_conversion(s, t);

    if (rc_gl_needs_drawing(conversion, t->format)) {
        rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, rc_gl_the_backend.window_framebuffer);
        rc_gl_convert(source, 0, size, conversion);
    }
    else {
        rc_gl_blit_to_window(source, size);
        if (conversion.opaque) {
            rc_gl_make_window_opaque();
        }
    }

    rc_gl_discard(source);
}


bool rc_gfx_present(void)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_surface *s = &b->surface;

    if (!b->initialised || rc_gfx_texture_is_none(s->current)) {
        return false;
    }

    rc_gl_texture t = rc_genpool_gl_texture_get(&b->textures, s->current);

    // With nothing in it (or that discarded), the texture is all zeros, transparent black, so the
    // window can be cleared to that instead, opaque if the surface is
    if (t.holders[0] != 0) {
        rc_gl_show_in_window(s, &t);
    }
    else {
        rc_gfx_color clear = {.a = s->alpha_mode == RC_GFX_ALPHA_MODE_OPAQUE ? 1.0f : 0.0f};

        rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, rc_gl_the_backend.window_framebuffer);
        rc_gl_clear_color(clear, RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    }

    // What stands in for a window (gfx/headless.h) is only read back
    if (!b->stand_in) {
        rc_gl_window_present(b->window, &b->context);
    }

    // The surface keeps the GL textures, its twin's too if the frame made it. The next frame's
    // texture is new, with a new handle, so views of this one are caught.
    s->storage = t.storage;
    rc_genpool_gl_texture_remove(&b->textures, s->current);
    s->current = (rc_gfx_texture) {0};
    return true;
}
