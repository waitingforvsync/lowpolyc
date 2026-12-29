// gl.h
//
// Private to richc_app: the OpenGL ES 3.0 types, constants and functions the GL backend uses,
// declared by hand so we need no GL headers or loader library. Each is added when the backend
// first needs it.
//
// Every function is called through rc_<name> (rc_glClear for glClear). The prefix keeps our names
// apart from any glClear the GL driver exports. Natively each is a pointer that rc_gl_load fills
// from the context. On wasm each is an import from the module richc, which gl.js supplies under
// its GL name.

#ifndef RC_APP_GL_H_
#define RC_APP_GL_H_

#include "platform/gl_context.h"

// ---- types ----

typedef uint32_t GLenum;
typedef uint32_t GLuint;
typedef uint32_t GLbitfield;
typedef int32_t GLint;
typedef int32_t GLsizei;
typedef intptr_t GLintptr;
typedef intptr_t GLsizeiptr;
typedef uint8_t GLboolean;
typedef float GLfloat;
typedef char GLchar;

// ---- constants ----

#define GL_FALSE 0
#define GL_TRUE 1
#define GL_NO_ERROR 0

#define GL_POINTS 0x0000
#define GL_LINES 0x0001
#define GL_LINE_STRIP 0x0003
#define GL_TRIANGLES 0x0004
#define GL_TRIANGLE_STRIP 0x0005

#define GL_NEVER 0x0200
#define GL_LESS 0x0201
#define GL_EQUAL 0x0202
#define GL_LEQUAL 0x0203
#define GL_GREATER 0x0204
#define GL_NOTEQUAL 0x0205
#define GL_GEQUAL 0x0206
#define GL_ALWAYS 0x0207

#define GL_FRONT 0x0404
#define GL_BACK 0x0405
#define GL_CW 0x0900
#define GL_CCW 0x0901
#define GL_CULL_FACE 0x0B44
#define GL_DEPTH_TEST 0x0B71
#define GL_DITHER 0x0BD0
#define GL_SCISSOR_TEST 0x0C11
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE0 0x84C0
#define GL_UNSIGNED_BYTE 0x1401
#define GL_FLOAT 0x1406
#define GL_RGBA 0x1908
#define GL_NEAREST 0x2600

#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_COLOR 0x1800
#define GL_DEPTH 0x1801
#define GL_RGBA8 0x8058
#define GL_SRGB8_ALPHA8 0x8C43
#define GL_RGBA16F 0x881A
#define GL_DEPTH_COMPONENT24 0x81A6

#define GL_ARRAY_BUFFER 0x8892
#define GL_STATIC_DRAW 0x88E4
#define GL_DYNAMIC_DRAW 0x88E8
#define GL_UNIFORM_BUFFER 0x8A11
#define GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT 0x8A34
#define GL_COPY_WRITE_BUFFER 0x8F37
#define GL_INVALID_INDEX 0xFFFFFFFFu

#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_INFO_LOG_LENGTH 0x8B84

#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00

// ---- functions ----

// Each function as X(return type, name, parameters).
#define RC_GL_FUNCTIONS(X) \
    X(void, glActiveTexture, (GLenum texture)) \
    X(void, glAttachShader, (GLuint program, GLuint shader)) \
    X(void, glBindBuffer, (GLenum target, GLuint buffer)) \
    X(void, glBindBufferRange, (GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size)) \
    X(void, glBindFramebuffer, (GLenum target, GLuint framebuffer)) \
    X(void, glBindTexture, (GLenum target, GLuint texture)) \
    X(void, glBindVertexArray, (GLuint array)) \
    X(void, glBlitFramebuffer, (GLint src_x0, GLint src_y0, GLint src_x1, GLint src_y1, GLint dst_x0, GLint dst_y0, \
                                GLint dst_x1, GLint dst_y1, GLbitfield mask, GLenum filter)) \
    X(void, glBufferData, (GLenum target, GLsizeiptr size, const void *data, GLenum usage)) \
    X(void, glBufferSubData, (GLenum target, GLintptr offset, GLsizeiptr size, const void *data)) \
    X(GLenum, glCheckFramebufferStatus, (GLenum target)) \
    X(void, glClearBufferfv, (GLenum buffer, GLint drawbuffer, const GLfloat *value)) \
    X(void, glColorMask, (GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha)) \
    X(void, glCompileShader, (GLuint shader)) \
    X(GLuint, glCreateProgram, (void)) \
    X(GLuint, glCreateShader, (GLenum type)) \
    X(void, glCullFace, (GLenum mode)) \
    X(void, glDeleteBuffers, (GLsizei n, const GLuint *buffers)) \
    X(void, glDeleteFramebuffers, (GLsizei n, const GLuint *framebuffers)) \
    X(void, glDeleteProgram, (GLuint program)) \
    X(void, glDeleteShader, (GLuint shader)) \
    X(void, glDeleteTextures, (GLsizei n, const GLuint *textures)) \
    X(void, glDeleteVertexArrays, (GLsizei n, const GLuint *arrays)) \
    X(void, glDepthFunc, (GLenum func)) \
    X(void, glDepthMask, (GLboolean flag)) \
    X(void, glDetachShader, (GLuint program, GLuint shader)) \
    X(void, glDisable, (GLenum cap)) \
    X(void, glDrawArraysInstanced, (GLenum mode, GLint first, GLsizei count, GLsizei instance_count)) \
    X(void, glEnable, (GLenum cap)) \
    X(void, glEnableVertexAttribArray, (GLuint index)) \
    X(void, glFramebufferTexture2D, (GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)) \
    X(void, glFrontFace, (GLenum mode)) \
    X(void, glGenBuffers, (GLsizei n, GLuint *buffers)) \
    X(void, glGenFramebuffers, (GLsizei n, GLuint *framebuffers)) \
    X(void, glGenTextures, (GLsizei n, GLuint *textures)) \
    X(void, glGenVertexArrays, (GLsizei n, GLuint *arrays)) \
    X(GLenum, glGetError, (void)) \
    X(void, glGetIntegerv, (GLenum pname, GLint *data)) \
    X(void, glGetProgramInfoLog, (GLuint program, GLsizei buf_size, GLsizei *length, GLchar *info_log)) \
    X(void, glGetProgramiv, (GLuint program, GLenum pname, GLint *params)) \
    X(void, glGetShaderInfoLog, (GLuint shader, GLsizei buf_size, GLsizei *length, GLchar *info_log)) \
    X(void, glGetShaderiv, (GLuint shader, GLenum pname, GLint *params)) \
    X(GLuint, glGetUniformBlockIndex, (GLuint program, const GLchar *name)) \
    X(void, glInvalidateFramebuffer, (GLenum target, GLsizei num_attachments, const GLenum *attachments)) \
    X(void, glLinkProgram, (GLuint program)) \
    X(void, glReadPixels, (GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void *pixels)) \
    X(void, glShaderSource, (GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length)) \
    X(void, glTexStorage2D, (GLenum target, GLsizei levels, GLenum internal_format, GLsizei width, GLsizei height)) \
    X(void, glUniformBlockBinding, (GLuint program, GLuint block_index, GLuint block_binding)) \
    X(void, glUseProgram, (GLuint program)) \
    X(void, glVertexAttribDivisor, (GLuint index, GLuint divisor)) \
    X(void, glVertexAttribPointer, (GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, \
                                    const void *pointer)) \
    X(void, glViewport, (GLint x, GLint y, GLsizei width, GLsizei height))

#if defined(__wasm__)

#define RC_GL_DECLARE_(ret, name, params) \
    __attribute__((import_module("richc"), import_name(#name))) ret rc_##name params;
RC_GL_FUNCTIONS(RC_GL_DECLARE_)
#undef RC_GL_DECLARE_

// The imports are bound when the module is instantiated, so there is nothing to look up.
static inline const char *rc_gl_load(const rc_gl_context *context)
{
    (void)context;
    return NULL;
}

#else

#define RC_GL_DECLARE_(ret, name, params) extern ret (*rc_##name) params;
RC_GL_FUNCTIONS(RC_GL_DECLARE_)
#undef RC_GL_DECLARE_

// Look up every function in context. Returns the name of the first one it lacks, or NULL once
// they are all found.
const char *rc_gl_load(const rc_gl_context *context);

#endif

#endif // RC_APP_GL_H_
