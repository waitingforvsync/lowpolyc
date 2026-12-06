// present.c
//
// The OpenGL ES 3.0 backend's conversion draws, which copy one texture to another converting its
// colours, and its present: the surface's texture copied to the window, flipped so row 0 is at the
// top, as WebGPU's canvas shows it.
//
// A conversion draw is a triangle covering the target, whose fragment shader fetches the source's
// texel, converts it, and writes it. It copies a texture's contents between its GL texture and its
// twin's (backend.h, rc_gl_storage), as ES 3.0 can't view a texture as another format, and keeps
// every byte: sRGB textures decode exactly when read, and the shader's encoding rounds back to the
// same bytes (measured on Mesa, and in Chrome on the GPU and SwiftShader, PLAN.md).
//
// A plain RGBA8 surface is copied to the window with glBlitFramebuffer. One drawn through an sRGB
// view can't be: a blit from its sRGB GL texture decodes, so would show linear values as if they
// were sRGB, too dark, and the window's framebuffer can't portably be sRGB in a browser. So it is
// drawn by a conversion draw that encodes, as is an RGBA16_FLOAT one, which a blit can't copy to
// the window's 8 bits.

#include "gfx/gl/backend.h"
#include "gfx/present.h"

// The conversion programs' vertex shader: a triangle covering the target, (-1, -1), (3, -1) and
// (-1, 3), from the vertex index alone, with no vertex buffers.
static const char rc_gl_conversion_vertex[] =
    "#version 300 es\n"
    "void main()\n"
    "{\n"
    "    vec2 corner = vec2(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID & 2) * 2 - 1));\n"
    "    gl_Position = vec4(corner, 0.0, 1.0);\n"
    "}\n";

// Their fragment shader, after a #version line and the defines that choose CONVERSION (an
// rc_gl_conversion) and FLIP: the source's texel for the fragment, converted. sRGB leaves alpha
// linear, so it passes as it is.
static const char rc_gl_conversion_fragment[] =
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D source;\n"
    "out vec4 colour;\n"
    "vec3 encode(vec3 linear)\n"
    "{\n"
    "    vec3 low = linear * 12.92;\n"
    "    vec3 high = 1.055 * pow(linear, vec3(1.0 / 2.4)) - 0.055;\n"
    "    return mix(high, low, lessThanEqual(linear, vec3(0.0031308)));\n"
    "}\n"
    "vec3 decode(vec3 encoded)\n"
    "{\n"
    "    vec3 low = encoded / 12.92;\n"
    "    vec3 high = pow((encoded + 0.055) / 1.055, vec3(2.4));\n"
    "    return mix(high, low, lessThanEqual(encoded, vec3(0.04045)));\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    ivec2 texel = ivec2(gl_FragCoord.xy);\n"
    "#if FLIP\n"
    "    texel.y = textureSize(source, 0).y - 1 - texel.y;\n"
    "#endif\n"
    "    vec4 value = texelFetch(source, texel, 0);\n"
    "#if CONVERSION == 1\n"
    "    value.rgb = encode(value.rgb);\n"
    "#elif CONVERSION == 2\n"
    "    value.rgb = decode(value.rgb);\n"
    "#endif\n"
    "    colour = value;\n"
    "}\n";

// A new conversion program for conversion, flipping if flip. Its sampler is left at texture unit
// 0.
static GLuint rc_gl_make_conversion_program(rc_gl_conversion conversion, bool flip)
{
    rc_arena scratch = rc_gl_the_backend.arena;
    rc_mstr fragment = rc_mstr_from_str(RC_STR("#version 300 es\n#define CONVERSION "), 1024, &scratch);

    rc_mstr_append_u32(&fragment, (uint32_t)conversion, &scratch);
    rc_mstr_append(&fragment, RC_STR("\n#define FLIP "), &scratch);
    rc_mstr_append_u32(&fragment, flip, &scratch);
    rc_mstr_append_char(&fragment, '\n', &scratch);
    rc_mstr_append(&fragment, rc_str_from_ptr(rc_gl_conversion_fragment, sizeof(rc_gl_conversion_fragment) - 1), &scratch);

    rc_str vertex = rc_str_from_ptr(rc_gl_conversion_vertex, sizeof(rc_gl_conversion_vertex) - 1);

    return rc_gl_program_make(vertex, fragment.view, RC_STR("rc_gl_convert"));
}


// The conversion program for conversion, flipping if flip, made the first time.
static GLuint rc_gl_conversion_program(rc_gl_conversion conversion, bool flip)
{
    GLuint *program = &rc_gl_the_backend.conversion_programs[conversion][flip];

    if (!*program) {
        *program = rc_gl_make_conversion_program(conversion, flip);
    }

    return *program;
}


void rc_gl_convert(GLuint source, rc_vec2i size, rc_gl_conversion conversion, bool flip)
{
    // A draw sets the state it needs itself, so what this leaves set does no harm
    rc_glDisable(GL_SCISSOR_TEST);
    rc_glDisable(GL_CULL_FACE);
    rc_glDisable(GL_DEPTH_TEST);
    rc_glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    rc_glViewport(0, 0, size.x, size.y);
    rc_glUseProgram(rc_gl_conversion_program(conversion, flip));
    rc_glBindVertexArray(0);
    rc_glActiveTexture(GL_TEXTURE0);
    rc_glBindTexture(GL_TEXTURE_2D, source);
    rc_glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 1);
    rc_glBindTexture(GL_TEXTURE_2D, 0);
}


// ---- presenting ----

// Copy the GL texture source, of size pixels, to the window with a blit.
static void rc_gl_blit_to_window(GLuint source, rc_vec2i size)
{
    rc_glBindFramebuffer(GL_READ_FRAMEBUFFER, rc_gl_framebuffer_for(source, 0));
    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    rc_glDisable(GL_SCISSOR_TEST);
    rc_glBlitFramebuffer(0, 0, size.x, size.y, 0, size.y, size.x, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}


// Let GL drop the contents of the GL texture source, which the next frame does not see.
static void rc_gl_discard(GLuint source)
{
    GLenum attachment = GL_COLOR_ATTACHMENT0;

    rc_glBindFramebuffer(GL_READ_FRAMEBUFFER, rc_gl_framebuffer_for(source, 0));
    rc_glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 1, &attachment);
}


// Copy the surface's texture t to the window, as the GL texture holding its contents needs, then
// let them go.
static void rc_gl_copy_to_window(const rc_gl_texture *t)
{
    GLuint source = t->storage.names[t->storage.current];

    if (t->storage.current == RC_GL_ENCODING_SRGB) {
        rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        rc_gl_convert(source, t->size, RC_GL_CONVERSION_ENCODE, true);
    }
    else if (t->format == RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT) {
        rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        rc_gl_convert(source, t->size, RC_GL_CONVERSION_NONE, true);
    }
    else {
        rc_gl_blit_to_window(source, t->size);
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

    // Never drawn to (or discarded), the texture is all zeros, so the window can be cleared
    // instead of copied to
    if (t.defined) {
        rc_gl_copy_to_window(&t);
    }
    else {
        rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        rc_gl_clear_color((rc_gfx_color) {0});
    }

    rc_gl_window_present(b->window, &b->context);

    // The surface keeps the GL textures, its twin's too if the frame made it. The next frame's
    // texture is new, with a new handle, so views of this one are caught.
    s->storage = t.storage;
    rc_genpool_gl_texture_remove(&b->textures, s->current);
    s->current = (rc_gfx_texture) {0};
    return true;
}
