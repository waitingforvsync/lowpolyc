// gfx.c
//
// The OpenGL ES 3.0 backend behind gfx.h: the device, the surface, textures, buffers, and the
// framebuffers render passes draw to. backend.h says how the backend fits together.

#include "gfx/gl/backend.h"
#include "gfx/present.h"
#include "richc/app/app.h"
#include "richc/print.h"

rc_gl_backend rc_gl_the_backend;

#ifndef NDEBUG
void rc_gl_report_errors(rc_str where)
{
    for (GLenum error = rc_glGetError(); error != GL_NO_ERROR; error = rc_glGetError()) {
        rc_arena scratch = rc_gl_the_backend.arena;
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


// True if GL's alignment for uniform buffer offsets divides WebGPU's, so every offset WebGPU
// allows is one GL allows.
static bool rc_gl_uniform_alignment_fits(void)
{
    GLint alignment = 0;

    rc_glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
    return alignment > 0 && RC_GL_UNIFORM_OFFSET_ALIGNMENT % (uint32_t)alignment == 0;
}


// The device, on context and the window: everything else starts empty. GL dithers colour by
// default, which WebGPU never does, so it is turned off for good.
static void rc_gl_backend_start(rc_gl_context context, rc_gl_window window)
{
    RC_ASSERT(rc_gl_uniform_alignment_fits());
    rc_glDisable(GL_DITHER);
    rc_gl_the_backend = (rc_gl_backend) {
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
    RC_ASSERT(!rc_gl_the_backend.initialised);

    rc_gl_context context = rc_gl_context_make();

    // rc_gl_context_make reports its own failures
    if (!context.context_) {
        return false;
    }

    return rc_gl_backend_start_on(context);
}


// Release the arena of mapping, if the buffer is mapped.
static void rc_gl_release_mapping(rc_gl_mapping *mapping)
{
    if (mapping->contents.data) {
        rc_arena_release(&mapping->arena);
        *mapping = (rc_gl_mapping) {0};
    }
}

// rc_genpool_gl_buffer_release_mappings(pool): release the arenas of buffers still mapped, which
// are their own
#define RC_GENPOOL_FOREACH_POOL rc_genpool_gl_buffer
#define RC_GENPOOL_FOREACH_FUNC(pool, handle) rc_gl_release_mapping(&rc_genpool_gl_buffer_at(pool, handle)->mapping)
#define RC_GENPOOL_FOREACH_NAME rc_genpool_gl_buffer_release_mappings
#include "richc/algorithm/genpool_foreach.template.h"


void rc_gfx_deinit(void)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    if (!b->initialised) {
        return;
    }

    // The context takes its GL objects with it (on wasm the page keeps it, and them), and the arena
    // takes the pools and arrays
    rc_genpool_gl_buffer_release_mappings(&b->buffers);
    rc_gl_window_release(&b->window, &b->context);
    rc_gl_context_release(&b->context);
    rc_arena_release(&b->arena);
    *b = (rc_gl_backend) {0};
}


// ---- framebuffers ----

// A new GL framebuffer drawing to the GL textures color and depth (0 for none).
static GLuint rc_gl_make_framebuffer(GLuint color, GLuint depth)
{
    GLuint framebuffer = 0;

    rc_glGenFramebuffers(1, &framebuffer);
    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
    rc_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    rc_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    RC_ASSERT(rc_glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    return framebuffer;
}


GLuint rc_gl_framebuffer_for(GLuint color, GLuint depth)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    for (uint32_t i = 0; i < b->framebuffers.num; i++) {
        rc_gl_framebuffer f = rc_array_gl_framebuffer_get(&b->framebuffers, i);

        if (f.color == color && f.depth == depth) {
            return f.framebuffer;
        }
    }

    rc_gl_framebuffer f = {.color = color, .depth = depth, .framebuffer = rc_gl_make_framebuffer(color, depth)};

    rc_array_gl_framebuffer_push(&b->framebuffers, f, &b->arena);
    return f.framebuffer;
}


// Delete every framebuffer drawing to the GL texture, which is going.
static void rc_gl_forget_framebuffers_of(GLuint texture)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    uint32_t i = 0;

    while (i < b->framebuffers.num) {
        rc_gl_framebuffer f = rc_array_gl_framebuffer_get(&b->framebuffers, i);

        if (f.color != texture && f.depth != texture) {
            i++;
            continue;
        }

        rc_glDeleteFramebuffers(1, &f.framebuffer);
        rc_array_gl_framebuffer_remove(&b->framebuffers, i);
    }
}


void rc_gl_clear_color(rc_gfx_color colour)
{
    GLfloat value[4] = {colour.r, colour.g, colour.b, colour.a};

    rc_glDisable(GL_SCISSOR_TEST);
    rc_glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    rc_glClearBufferfv(GL_COLOR, 0, value);
}


void rc_gl_clear_depth(float depth)
{
    rc_glDisable(GL_SCISSOR_TEST);
    rc_glDepthMask(GL_TRUE);
    rc_glClearBufferfv(GL_DEPTH, 0, &depth);
}


// ---- the surface ----

uint8_t rc_gfx_surface_preferred_format(void)
{
    RC_ASSERT(rc_gl_the_backend.initialised);
    return RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM;
}


void rc_gfx_surface_configure(const rc_gfx_surface_desc *desc)
{
    RC_ASSERT(rc_gl_the_backend.initialised);
    RC_ASSERT(desc);

    // The texture is copied to the window, so it must have a format that copies to the window's
    RC_ASSERT(desc->format == RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM);
    rc_gl_the_backend.surface.format = desc->format;
}


// A new 2D GL texture of format and size, with levels mips.
static GLuint rc_gl_make_texture(GLenum format, rc_vec2i size, uint32_t levels)
{
    GLuint texture = 0;

    rc_glGenTextures(1, &texture);
    rc_glBindTexture(GL_TEXTURE_2D, texture);
    rc_glTexStorage2D(GL_TEXTURE_2D, (GLsizei)levels, format, size.x, size.y);
    rc_glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}


// Make the surface's GL texture size pixels in size, in place of any it had.
static void rc_gl_resize_surface(rc_gl_surface *s, rc_vec2i size)
{
    if (s->texture) {
        rc_gl_forget_framebuffers_of(s->texture);
        rc_glDeleteTextures(1, &s->texture);
    }

    s->texture = rc_gl_make_texture(GL_RGBA8, size, 1);
    s->size = size;
}


rc_gfx_texture rc_gfx_surface_current_texture(void)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_surface *s = &b->surface;

    RC_ASSERT(s->format != RC_GFX_TEXTURE_FORMAT_NONE);
    if (rc_gfx_texture_is_none(s->current)) {
        // A window with no area still has a texture, of one pixel
        rc_vec2i size = rc_vec2i_component_max(rc_app_size(), rc_vec2i_make(1, 1));

        if (!rc_vec2i_is_equal(size, s->size)) {
            rc_gl_resize_surface(s, size);
        }

        rc_gl_texture texture = {.name = s->texture, .size = size, .mip_level_count = 1, .format = s->format, .surface = true};

        s->current = rc_genpool_gl_texture_add(&b->textures, texture, &b->arena);
    }

    return s->current;
}


// Copy the surface's texture to the window, flipped so row 0 is at the top, then let GL drop the
// texture's contents, which the next frame does not see.
static void rc_gl_copy_surface_to_window(const rc_gl_surface *s)
{
    GLenum attachment = GL_COLOR_ATTACHMENT0;

    rc_glBindFramebuffer(GL_READ_FRAMEBUFFER, rc_gl_framebuffer_for(s->texture, 0));
    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    rc_glDisable(GL_SCISSOR_TEST);
    rc_glBlitFramebuffer(0, 0, s->size.x, s->size.y, 0, s->size.y, s->size.x, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    rc_glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 1, &attachment);
}


bool rc_gfx_present(void)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_surface *s = &b->surface;

    if (!b->initialised || rc_gfx_texture_is_none(s->current)) {
        return false;
    }

    // Never drawn to (or discarded), the texture is all zeros, so the window can be cleared
    // instead of copied to
    if (rc_genpool_gl_texture_get(&b->textures, s->current).defined) {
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
    return true;
}


// ---- textures ----

// The GL format for an rc_gfx_texture_format.
static GLenum rc_gl_texture_format(uint8_t format)
{
    switch ((rc_gfx_texture_format)format) {
        case RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM:
            return GL_RGBA8;
        case RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS:
            return GL_DEPTH_COMPONENT24;
        default:
            RC_UNREACHABLE();
    }
}


// How many mips a texture of size (at least 1 by 1) can have, down to 1 by 1: one for each bit of
// its larger side.
static uint32_t rc_gl_max_mip_levels(rc_vec2i size)
{
    return 32 - rc_clz_u32((uint32_t)rc_max_i32(size.x, size.y));
}


rc_gfx_texture rc_gfx_texture_make(const rc_gfx_texture_desc *desc)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    RC_ASSERT(b->initialised);
    RC_ASSERT(desc);

    rc_vec2i size = rc_vec2i_make(desc->size.x, desc->size.y);
    uint32_t levels = desc->mip_level_count ? desc->mip_level_count : 1;

    // 2D textures to draw to are all there are so far
    RC_ASSERT(size.x > 0 && size.y > 0 && desc->size.z <= 1);
    RC_ASSERT(desc->usage == RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT);
    RC_ASSERT(levels <= rc_gl_max_mip_levels(size));

    rc_gl_texture texture = {
        .name = rc_gl_make_texture(rc_gl_texture_format(desc->format), size, levels),
        .size = size,
        .mip_level_count = levels,
        .format = desc->format
    };

    return rc_genpool_gl_texture_add(&b->textures, texture, &b->arena);
}


void rc_gfx_texture_release(rc_gfx_texture texture)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_texture t = rc_genpool_gl_texture_get(&b->textures, texture);

    // The surface owns its textures
    RC_ASSERT(!t.surface);
    rc_gl_forget_framebuffers_of(t.name);
    rc_glDeleteTextures(1, &t.name);
    rc_genpool_gl_texture_remove(&b->textures, texture);
}


rc_gfx_texture_view rc_gfx_texture_view_make(rc_gfx_texture texture, const rc_gfx_texture_view_desc *desc)
{
    rc_gl_texture t = rc_genpool_gl_texture_get(&rc_gl_the_backend.textures, texture);
    rc_gfx_texture_view_desc whole = {0};
    const rc_gfx_texture_view_desc *d = desc ? desc : &whole;

    RC_ASSERT(d->base_mip_level < t.mip_level_count);

    uint32_t rest = t.mip_level_count - d->base_mip_level;
    uint32_t count = d->mip_level_count ? d->mip_level_count : rest;

    RC_ASSERT(count <= rest);
    return (rc_gfx_texture_view) {.texture = texture, .base_mip_level = d->base_mip_level, .mip_level_count = count};
}


// ---- buffers ----

// Every rc_gfx_buffer_usage bit.
#define RC_GL_BUFFER_USAGES (RC_GFX_BUFFER_USAGE_COPY_DST | RC_GFX_BUFFER_USAGE_VERTEX | RC_GFX_BUFFER_USAGE_UNIFORM)

// How many bytes of zeros a new buffer is filled from at a time.
#define RC_GL_ZERO_BLOCK 65536u

// Give the GL buffer bound to GL_COPY_WRITE_BUFFER size bytes of zeros. GL leaves a new buffer's
// contents undefined, and WebGPU's are zeros.
static void rc_gl_fill_with_zeros(uint32_t size, GLenum hint)
{
    rc_arena scratch = rc_gl_the_backend.arena;
    uint32_t block = rc_max_u32(rc_min_u32(size, RC_GL_ZERO_BLOCK), 4);
    const uint8_t *zeros = rc_arena_alloc_zero(&scratch, block);

    rc_glBufferData(GL_COPY_WRITE_BUFFER, (GLsizeiptr)size, NULL, hint);
    for (uint32_t offset = 0; offset < size; offset += block) {
        uint32_t part = rc_min_u32(block, size - offset);

        rc_glBufferSubData(GL_COPY_WRITE_BUFFER, (GLintptr)offset, (GLsizeiptr)part, zeros);
    }
}


// GL's usage hint for a buffer used as usage says: one the queue writes changes often.
static GLenum rc_gl_buffer_hint(uint32_t usage)
{
    return (usage & RC_GFX_BUFFER_USAGE_COPY_DST) ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW;
}


// The contents of the new buffer desc describes while it is mapped: if it is mapped at creation,
// zeros, in an arena of their own.
static rc_gl_mapping rc_gl_mapping_make(const rc_gfx_buffer_desc *desc)
{
    if (!desc->mapped_at_creation) {
        return (rc_gl_mapping) {0};
    }

    rc_arena arena = rc_arena_make_default();
    uint8_t *data = rc_arena_alloc_zero(&arena, rc_max_u32(desc->size, 4));

    return (rc_gl_mapping) {.arena = arena, .contents = {.data = data, .num = desc->size}};
}


// A new GL buffer of size bytes for usage, as zeros, or with no contents yet if it is mapped, as
// unmap gives it them. Buffers are only ever written through GL_COPY_WRITE_BUFFER (see PLAN.md,
// "The GL backend", for what that means for index buffers on WebGL2).
static GLuint rc_gl_make_buffer(uint32_t size, uint32_t usage, bool mapped)
{
    GLuint buffer = 0;

    rc_glGenBuffers(1, &buffer);
    if (!mapped) {
        rc_glBindBuffer(GL_COPY_WRITE_BUFFER, buffer);
        rc_gl_fill_with_zeros(size, rc_gl_buffer_hint(usage));
    }

    return buffer;
}


rc_gfx_buffer rc_gfx_buffer_make(const rc_gfx_buffer_desc *desc)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    RC_ASSERT(b->initialised);
    RC_ASSERT(desc);
    RC_ASSERT(desc->size % 4 == 0);
    RC_ASSERT(desc->usage != 0 && (desc->usage & ~(uint32_t)RC_GL_BUFFER_USAGES) == 0);

    rc_gl_buffer buffer = {
        .name = rc_gl_make_buffer(desc->size, desc->usage, desc->mapped_at_creation),
        .size = desc->size,
        .usage = desc->usage,
        .mapping = rc_gl_mapping_make(desc)
    };

    return rc_genpool_gl_buffer_add(&b->buffers, buffer, &b->arena);
}


void rc_gfx_buffer_release(rc_gfx_buffer buffer)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_buffer *gl_buffer = rc_genpool_gl_buffer_at(&b->buffers, buffer);

    rc_gl_release_mapping(&gl_buffer->mapping);
    rc_glDeleteBuffers(1, &gl_buffer->name);
    rc_genpool_gl_buffer_remove(&b->buffers, buffer);
}


rc_span_bytes rc_gfx_buffer_mapped_range(rc_gfx_buffer buffer)
{
    rc_gl_buffer b = rc_genpool_gl_buffer_get(&rc_gl_the_backend.buffers, buffer);

    RC_ASSERT(b.mapping.contents.data);
    return b.mapping.contents;
}


void rc_gfx_buffer_unmap(rc_gfx_buffer buffer)
{
    rc_gl_buffer *b = rc_genpool_gl_buffer_at(&rc_gl_the_backend.buffers, buffer);

    RC_ASSERT(b->mapping.contents.data);
    rc_glBindBuffer(GL_COPY_WRITE_BUFFER, b->name);
    rc_glBufferData(GL_COPY_WRITE_BUFFER, (GLsizeiptr)b->size, b->mapping.contents.data, rc_gl_buffer_hint(b->usage));
    rc_gl_release_mapping(&b->mapping);
}


void rc_gfx_queue_write_buffer(rc_gfx_buffer buffer, uint32_t offset, rc_view_bytes data)
{
    rc_gl_buffer b = rc_genpool_gl_buffer_get(&rc_gl_the_backend.buffers, buffer);

    RC_ASSERT(!b.mapping.contents.data && (b.usage & RC_GFX_BUFFER_USAGE_COPY_DST));
    RC_ASSERT(offset % 4 == 0 && data.num % 4 == 0);
    RC_ASSERT(offset <= b.size && data.num <= b.size - offset);

    // Command buffers replay at submit, so those submitted before this saw the old data, and those
    // submitted after see the new
    rc_glBindBuffer(GL_COPY_WRITE_BUFFER, b.name);
    rc_glBufferSubData(GL_COPY_WRITE_BUFFER, (GLintptr)offset, (GLsizeiptr)data.num, data.data);
}
