// gfx.c
//
// The OpenGL ES 3.0 backend behind gfx.h: the device, the surface, textures, buffers, and the
// framebuffers render passes draw to. backend.h says how the backend fits together.

#include "gfx/gl/backend.h"
#include "gfx/headless.h"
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


// Whether context can draw to RGBA16_FLOAT textures, which WebGPU always can, enabling it on wasm.
static bool rc_gl_has_float_attachments(const rc_gl_context *context)
{
    return rc_gl_context_enable_extension(context, "EXT_color_buffer_float") ||
           rc_gl_context_enable_extension(context, "EXT_color_buffer_half_float");
}


// The device, on context and the window, or with no window if headless_size isn't zero:
// everything else starts empty. GL dithers colour by default, which WebGPU never does, so it is
// turned off for good.
static void rc_gl_backend_start(rc_gl_context context, rc_gl_window window, rc_vec2i headless_size)
{
    RC_ASSERT(rc_gl_uniform_alignment_fits());
    rc_glDisable(GL_DITHER);
    rc_gl_the_backend = (rc_gl_backend) {
        .initialised = true,
        .context = context,
        .window = window,
        .arena = rc_arena_make_default(),
        .headless_size = headless_size,
        .float_attachments = rc_gl_has_float_attachments(&context)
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

    rc_gl_backend_start(context, window, (rc_vec2i) {0});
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


// ---- texture formats ----

// The GL format for an rc_gfx_texture_format.
static GLenum rc_gl_texture_format(uint8_t format)
{
    // BGRA is held as RGBA, as ES 3.0 and WebGL2 can't draw to BGRA: only copies between textures
    // and buffers see the order of the bytes, and they will swap it
    switch ((rc_gfx_texture_format)format) {
        case RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM:
        case RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM:
            return GL_RGBA8;
        case RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB:
        case RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB:
            return GL_SRGB8_ALPHA8;
        case RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT:
            return GL_RGBA16F;
        case RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS:
            return GL_DEPTH_COMPONENT24;
        default:
            RC_UNREACHABLE();
    }
}


// The sRGB twin of a plain format, or the plain twin of an sRGB format, or NONE if it has none.
static uint8_t rc_gl_twin_of(uint8_t format)
{
    switch ((rc_gfx_texture_format)format) {
        case RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM:
            return RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB;
        case RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB:
            return RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM;
        case RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM:
            return RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB;
        case RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB:
            return RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM;
        default:
            return RC_GFX_TEXTURE_FORMAT_NONE;
    }
}


// The encoding of format's GL texture.
static rc_gl_encoding rc_gl_encoding_of(uint8_t format)
{
    bool srgb = format == RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM_SRGB || format == RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB;

    return srgb ? RC_GL_ENCODING_SRGB : RC_GL_ENCODING_PLAIN;
}


// The twin among view_formats, a list of rc_gfx_texture_format ended by the first NONE (with only
// NONE after it), of a texture of format, or NONE. Each must be format or its twin, as in WebGPU.
static uint8_t rc_gl_twin_among(uint8_t format, const uint8_t view_formats[RC_GFX_MAX_VIEW_FORMATS])
{
    uint8_t twin = RC_GFX_TEXTURE_FORMAT_NONE;
    bool ended = false;

    for (uint32_t i = 0; i < RC_GFX_MAX_VIEW_FORMATS; i++) {
        uint8_t view_format = view_formats[i];

        ended = ended || view_format == RC_GFX_TEXTURE_FORMAT_NONE;
        RC_ASSERT(ended ? view_format == RC_GFX_TEXTURE_FORMAT_NONE : (view_format == format || view_format == rc_gl_twin_of(format)));
        if (!ended && view_format != format) {
            twin = view_format;
        }
    }

    return twin;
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


// GL storage for a texture of format: no GL textures yet, each made when a view needs it, and the
// contents (undefined) in its own encoding's.
static rc_gl_storage rc_gl_make_storage(uint8_t format)
{
    return (rc_gl_storage) {.current = (uint8_t)rc_gl_encoding_of(format)};
}


// Delete storage's GL textures, and the framebuffers drawing to them, and zero it.
static void rc_gl_release_storage(rc_gl_storage *storage)
{
    for (uint32_t i = 0; i < RC_GL_ENCODING_COUNT; i++) {
        if (storage->names[i]) {
            rc_gl_forget_framebuffers_of(storage->names[i]);
            rc_glDeleteTextures(1, &storage->names[i]);
        }
    }

    *storage = (rc_gl_storage) {0};
}


// Check that format can be the format of a texture drawn to: WebGPU can draw to RGBA16_FLOAT
// always, ES 3.0 and WebGL2 only with an extension. Reported, then asserted, as nothing can be
// done without it.
static void rc_gl_check_drawable(uint8_t format, rc_str where)
{
    bool drawable = format != RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT || rc_gl_the_backend.float_attachments;

    if (!drawable) {
        rc_arena scratch = rc_gl_the_backend.arena;
        rc_mstr message = rc_mstr_from_str(where, 128, &scratch);

        rc_mstr_append(&message, RC_STR(": this GPU can't draw to RGBA16_FLOAT (no EXT_color_buffer_float)\n"), &scratch);
        rc_print_err(message.view);
    }

    RC_ASSERT(drawable);
}


// ---- the surface ----

// Have the window show colours as display-p3 if it can and the surface has colours outside srgb
// to show: its colour space is a display-p3 one, or it is RGBA16_FLOAT, whose srgb values can go
// beyond srgb's gamut. Otherwise as srgb, which an 8-bit srgb surface is blitted to as it is.
// Returns whether it shows display-p3. Tone mapping needs nothing: EXTENDED is shown as STANDARD,
// as no window can show more (gfx.h), and both clamp to the window's range.
static bool rc_gl_shows_display_p3(uint8_t color_space, uint8_t format)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    bool wide = rc_gl_is_p3_space(color_space) || format == RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT;

    // What stands in for a window is srgb
    if (b->stand_in) {
        return false;
    }

    return rc_gl_window_show_display_p3(b->window, &b->context, wide);
}


uint8_t rc_gfx_surface_preferred_format(void)
{
    RC_ASSERT(rc_gl_the_backend.initialised);
    return RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM;
}


// Whether format, an rc_gfx_texture_format, is one a surface can have, as a WebGPU canvas can.
static bool rc_gl_is_surface_format(uint8_t format)
{
    switch ((rc_gfx_texture_format)format) {
        case RC_GFX_TEXTURE_FORMAT_RGBA8_UNORM:
        case RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM:
        case RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT:
            return true;
        default:
            return false;
    }
}


void rc_gfx_surface_configure(const rc_gfx_surface_desc *desc)
{
    RC_ASSERT(rc_gl_the_backend.initialised);
    RC_ASSERT(desc);

    rc_gl_surface *s = &rc_gl_the_backend.surface;

    // Never an sRGB format, as in WebGPU: an sRGB view format instead
    RC_ASSERT(rc_gl_is_surface_format(desc->format));
    RC_ASSERT(desc->usage == 0 || desc->usage == RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT);
    RC_ASSERT(desc->color_space <= RC_GFX_COLOR_SPACE_DISPLAY_P3_LINEAR);
    RC_ASSERT(desc->tone_mapping.mode <= RC_GFX_TONE_MAPPING_MODE_EXTENDED);
    RC_ASSERT(desc->alpha_mode <= RC_GFX_ALPHA_MODE_PREMULTIPLIED);
    rc_gl_check_drawable(desc->format, RC_STR("rc_gfx_surface_configure"));

    // Configured again between frames differently, the next frame's GL textures are made anew
    uint8_t twin = rc_gl_twin_among(desc->format, desc->view_formats);

    RC_ASSERT(rc_gfx_texture_is_none(s->current));
    if (desc->format != s->format || twin != s->twin) {
        s->size = (rc_vec2i) {0};
    }

    s->format = desc->format;
    s->twin = twin;
    s->color_space = desc->color_space;
    s->alpha_mode = desc->alpha_mode;
    s->window_p3 = rc_gl_shows_display_p3(desc->color_space, desc->format);
}


// The size of the window, or of what stands in for it with no window.
static rc_vec2i rc_gl_window_size(void)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    return b->stand_in ? b->headless_size : rc_app_size();
}


rc_gfx_texture rc_gfx_surface_current_texture(void)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_surface *s = &b->surface;

    RC_ASSERT(s->format != RC_GFX_TEXTURE_FORMAT_NONE);
    if (rc_gfx_texture_is_none(s->current)) {
        // A window with no area still has a texture, of one pixel
        rc_vec2i size = rc_vec2i_component_max(rc_gl_window_size(), rc_vec2i_make(1, 1));

        if (!rc_vec2i_is_equal(size, s->size)) {
            rc_gl_release_storage(&s->storage);
            s->storage = rc_gl_make_storage(s->format);
            s->size = size;
        }

        rc_gl_texture texture = {
            .storage = s->storage,
            .size = size,
            .mip_level_count = 1,
            .format = s->format,
            .twin = s->twin,
            .surface = true
        };

        s->current = rc_genpool_gl_texture_add(&b->textures, texture, &b->arena);
    }

    return s->current;
}


// ---- textures ----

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
    rc_gl_check_drawable(desc->format, RC_STR("rc_gfx_texture_make"));

    rc_gl_texture texture = {
        .storage = rc_gl_make_storage(desc->format),
        .size = size,
        .mip_level_count = levels,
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


rc_gfx_texture_view rc_gfx_texture_view_make(rc_gfx_texture texture, const rc_gfx_texture_view_desc *desc)
{
    rc_gl_texture t = rc_genpool_gl_texture_get(&rc_gl_the_backend.textures, texture);
    rc_gfx_texture_view_desc whole = {0};
    const rc_gfx_texture_view_desc *d = desc ? desc : &whole;
    uint8_t format = d->format ? d->format : t.format;

    RC_ASSERT(rc_gl_is_view_format_of(format, &t));
    RC_ASSERT(d->base_mip_level < t.mip_level_count);

    uint32_t rest = t.mip_level_count - d->base_mip_level;
    uint32_t count = d->mip_level_count ? d->mip_level_count : rest;

    RC_ASSERT(count <= rest);
    return (rc_gfx_texture_view) {.texture = texture, .format = format, .base_mip_level = d->base_mip_level, .mip_level_count = count};
}


// Give the GL texture of encoding t's contents, from the one holding them.
static void rc_gl_move_contents(const rc_gl_texture *t, rc_gl_encoding encoding)
{
    rc_gl_conversion conversion = {
        .srgb_source = t->storage.current == RC_GL_ENCODING_SRGB,
        .srgb_target = encoding == RC_GL_ENCODING_SRGB
    };

    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, rc_gl_framebuffer_for(t->storage.names[encoding], 0));
    rc_gl_convert(t->storage.names[t->storage.current], t->size, conversion);
}


// True if t has contents, and they are not in its GL texture for encoding.
static bool rc_gl_has_contents_elsewhere(const rc_gl_texture *t, rc_gl_encoding encoding)
{
    return t->defined && t->storage.current != encoding;
}


GLuint rc_gl_texture_name_for(rc_gfx_texture texture, uint8_t view_format, bool keep)
{
    rc_gl_texture *t = rc_genpool_gl_texture_at(&rc_gl_the_backend.textures, texture);
    rc_gl_encoding encoding = rc_gl_encoding_of(view_format);

    if (!t->storage.names[encoding]) {
        t->storage.names[encoding] = rc_gl_make_texture(rc_gl_texture_format(view_format), t->size, t->mip_level_count);
    }

    // What isn't defined reads as zeros, which the render pass clears it to
    if (keep && rc_gl_has_contents_elsewhere(t, encoding)) {
        rc_gl_move_contents(t, encoding);
    }

    t->storage.current = (uint8_t)encoding;
    return t->storage.names[encoding];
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


// ---- with no window ----

bool rc_gfx_init_headless(rc_vec2i size)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    RC_ASSERT(!b->initialised);
    RC_ASSERT(size.x > 0 && size.y > 0);

    rc_gl_context context = rc_gl_context_make_headless();

    if (!context.context_) {
        return false;
    }

    if (!rc_gl_load_all(&context)) {
        rc_gl_context_release(&context);
        return false;
    }

    rc_gl_backend_start(context, (rc_gl_window) {0}, size);
    b->stand_in = rc_gl_make_texture(GL_RGBA8, size, 1);
    b->window_framebuffer = rc_gl_framebuffer_for(b->stand_in, 0);
    return true;
}


// Read row (from GL's row 0, at the bottom) of the RGBA8 framebuffer bound for reading, as wide as
// image, into image's row at.
static void rc_gl_read_row(rc_image image, int32_t row, int32_t at)
{
    rc_glReadPixels(0, row, image.size.x, 1, GL_RGBA, GL_UNSIGNED_BYTE, rc_image_row(image, at).data);
}


// Swap red and blue in each of image's pixels, from the RGBA GL holds a BGRA texture's as to the
// BGRA WebGPU's bytes are.
static void rc_gl_swap_red_and_blue(rc_image image)
{
    for (int32_t y = 0; y < image.size.y; y++) {
        uint8_t *row = rc_image_row(image, y).data;

        for (int32_t x = 0; x < image.size.x; x++) {
            uint8_t red = row[4 * x];

            row[4 * x] = row[4 * x + 2];
            row[4 * x + 2] = red;
        }
    }
}


rc_image rc_gfx_read_surface(rc_arena *arena)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_texture t = rc_genpool_gl_texture_get(&b->textures, b->surface.current);
    rc_image image = rc_image_make_zero(t.size, RC_PIXEL_FORMAT_RGBA8, arena);

    RC_ASSERT(t.format != RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT);
    if (!t.defined) {
        return image;
    }

    // GL's row 0 holds WebGPU's top row, as vertex shaders flip y
    rc_glBindFramebuffer(GL_READ_FRAMEBUFFER, rc_gl_framebuffer_for(t.storage.names[t.storage.current], 0));
    for (int32_t y = 0; y < t.size.y; y++) {
        rc_gl_read_row(image, y, y);
    }

    if (t.format == RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM || t.format == RC_GFX_TEXTURE_FORMAT_BGRA8_UNORM_SRGB) {
        rc_gl_swap_red_and_blue(image);
    }

    return image;
}


rc_image rc_gfx_read_window(rc_arena *arena)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_image image = rc_image_make_zero(b->headless_size, RC_PIXEL_FORMAT_RGBA8, arena);

    RC_ASSERT(b->stand_in);

    // A window's row 0 is at the bottom
    rc_glBindFramebuffer(GL_READ_FRAMEBUFFER, b->window_framebuffer);
    for (int32_t y = 0; y < image.size.y; y++) {
        rc_gl_read_row(image, image.size.y - 1 - y, y);
    }

    return image;
}
