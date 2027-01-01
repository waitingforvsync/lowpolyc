// gfx.c
//
// The OpenGL ES 3.0 backend behind gfx.h: the device, the surface, buffers, and the framebuffers
// render passes draw to. backend.h says how the backend fits together.

#include "gfx/gl/backend.h"
#include "gfx/headless.h"
#include "richc/app/app.h"
#include "richc/print.h"

rc_gl_backend rc_gl_the_backend;

#ifndef NDEBUG
void rc_gl_report_errors(rc_str where)
{
    bool failed = false;

    for (GLenum error = rc_glGetError(); error != GL_NO_ERROR; error = rc_glGetError()) {
        rc_arena scratch = rc_gl_the_backend.arena;
        rc_mstr message = rc_mstr_from_str(where, 64, &scratch);

        rc_mstr_append(&message, RC_STR(": GL error 0x"), &scratch);
        rc_mstr_append_hex16(&message, (uint16_t)error, &scratch);
        rc_mstr_append_char(&message, '\n', &scratch);
        rc_print_err(message.view);
        failed = true;
    }

    // Only tests have no window (gfx/headless.h). GL skips what it refuses, which their pixels may
    // not show.
    RC_ASSERT(!failed || !rc_gl_the_backend.stand_in);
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


// GL's value for limit.
static GLint rc_gl_limit(GLenum limit)
{
    GLint value = 0;

    rc_glGetIntegerv(limit, &value);
    return value;
}


// Check that GL allows what gfx.h does, most of which ES 3.0 doesn't promise: its alignment for
// uniform buffer offsets divides WebGPU's, and its textures can be as big.
static void rc_gl_check_limits(void)
{
    GLint alignment = rc_gl_limit(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT);

    RC_ASSERT(alignment > 0 && RC_GL_UNIFORM_OFFSET_ALIGNMENT % (uint32_t)alignment == 0);
    RC_ASSERT(rc_gl_limit(GL_MAX_TEXTURE_SIZE) >= RC_GL_MAX_TEXTURE_SIZE);
    RC_ASSERT(rc_gl_limit(GL_MAX_CUBE_MAP_TEXTURE_SIZE) >= RC_GL_MAX_TEXTURE_SIZE);
    RC_ASSERT(rc_gl_limit(GL_MAX_3D_TEXTURE_SIZE) >= RC_GL_MAX_3D_TEXTURE_SIZE);
    RC_ASSERT(rc_gl_limit(GL_MAX_ARRAY_TEXTURE_LAYERS) >= RC_GL_MAX_ARRAY_LAYERS);
}


// The most a sampler's anisotropy can be in context, enabling the extension it needs on wasm.
static uint32_t rc_gl_max_anisotropy(const rc_gl_context *context)
{
    GLint anisotropy = 1;

    if (rc_gl_context_enable_extension(context, "EXT_texture_filter_anisotropic")) {
        rc_glGetIntegerv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &anisotropy);
    }

    return (uint32_t)rc_max_i32(anisotropy, 1);
}


// The device, on context and the window, or with no window if headless_size isn't zero: everything
// else starts empty. GL dithers colour by default, which WebGPU never does, so it is turned off for
// good. We write rows of texels with no gaps, where GL expects them 4-byte aligned by default.
static void rc_gl_backend_start(rc_gl_context context, rc_gl_window window, rc_vec2i headless_size)
{
    rc_gl_check_limits();
    rc_glDisable(GL_DITHER);
    rc_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    rc_gl_the_backend = (rc_gl_backend) {
        .initialised = true,
        .context = context,
        .window = window,
        .arena = rc_arena_make_default(),
        .headless_size = headless_size,
        .draws_floats = rc_gl_context_enable_extension(&context, "EXT_color_buffer_float"),
        .draws_half_floats = rc_gl_context_enable_extension(&context, "EXT_color_buffer_half_float"),
        .max_anisotropy = rc_gl_max_anisotropy(&context)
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

// Attach image, if there is one, to the framebuffer bound for drawing.
static void rc_gl_attach(GLenum attachment, rc_gl_image image)
{
    GLint level = (GLint)image.level;

    if (image.name == 0) {
        return;
    }

    switch (image.target) {
        case GL_TEXTURE_2D:
            rc_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, attachment, GL_TEXTURE_2D, image.name, level);
            break;

        case GL_TEXTURE_CUBE_MAP:
            rc_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, attachment, GL_TEXTURE_CUBE_MAP_POSITIVE_X + image.layer, image.name, level);
            break;

        default:
            rc_glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, attachment, image.name, level, (GLint)image.layer);
            break;
    }
}


GLuint rc_gl_make_framebuffer(rc_gl_image color, rc_gl_image depth)
{
    GLuint framebuffer = 0;

    rc_glGenFramebuffers(1, &framebuffer);
    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
    rc_gl_attach(GL_COLOR_ATTACHMENT0, color);
    rc_gl_attach(GL_DEPTH_ATTACHMENT, depth);
    RC_ASSERT(rc_glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    return framebuffer;
}


// True if a and b are the same image.
static bool rc_gl_is_same_image(rc_gl_image a, rc_gl_image b)
{
    return a.name == b.name && a.level == b.level && a.layer == b.layer;
}


GLuint rc_gl_framebuffer_for(rc_gl_image color, rc_gl_image depth)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    for (uint32_t i = 0; i < b->framebuffers.num; i++) {
        rc_gl_framebuffer f = rc_array_gl_framebuffer_get(&b->framebuffers, i);

        if (rc_gl_is_same_image(f.color, color) && rc_gl_is_same_image(f.depth, depth)) {
            return f.framebuffer;
        }
    }

    rc_gl_framebuffer f = {.color = color, .depth = depth, .framebuffer = rc_gl_make_framebuffer(color, depth)};

    rc_array_gl_framebuffer_push(&b->framebuffers, f, &b->arena);
    return f.framebuffer;
}


void rc_gl_forget_framebuffers_of(GLuint texture)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    uint32_t i = 0;

    while (i < b->framebuffers.num) {
        rc_gl_framebuffer f = rc_array_gl_framebuffer_get(&b->framebuffers, i);

        if (f.color.name != texture && f.depth.name != texture) {
            i++;
            continue;
        }

        rc_glDeleteFramebuffers(1, &f.framebuffer);
        rc_array_gl_framebuffer_remove(&b->framebuffers, i);
    }
}


// How many bits a channel of an integer format of GL type has: its alpha channel if alpha, or else
// one of its colours.
static uint32_t rc_gl_channel_bits(GLenum type, bool alpha)
{
    switch (type) {
        case GL_BYTE:
        case GL_UNSIGNED_BYTE:
            return 8;
        case GL_SHORT:
        case GL_UNSIGNED_SHORT:
            return 16;
        case GL_INT:
        case GL_UNSIGNED_INT:
            return 32;
        case GL_UNSIGNED_INT_2_10_10_10_REV:
            return alpha ? 2 : 10;
        default:
            RC_UNREACHABLE();
    }
}


// value as an unsigned integer of bits bits, clamped to the values it can have, as GL doesn't
// promise to. A float can round up past them all, and converting one that has is undefined in C.
static GLuint rc_gl_clear_uint(float value, uint32_t bits)
{
    uint32_t max = UINT32_MAX >> (32 - bits);

    if (!(value > 0.0f)) {
        return 0;
    }

    return value >= 4294967296.0f ? max : rc_min_u32((uint32_t)value, max);
}


// value as a signed integer of bits bits, clamped to the values it can have.
static GLint rc_gl_clear_int(float value, uint32_t bits)
{
    int32_t max = INT32_MAX >> (32 - bits);
    int32_t min = -max - 1;

    if (value >= 2147483648.0f) {
        return max;
    }

    return value > -2147483648.0f ? rc_max_i32(rc_min_i32((int32_t)value, max), min) : min;
}


// Clear the colour buffer, of an unsigned integer format of GL type, to colour.
static void rc_gl_clear_color_uint(rc_gfx_color colour, GLenum type)
{
    uint32_t bits = rc_gl_channel_bits(type, false);
    GLuint value[4] = {
        rc_gl_clear_uint(colour.r, bits),
        rc_gl_clear_uint(colour.g, bits),
        rc_gl_clear_uint(colour.b, bits),
        rc_gl_clear_uint(colour.a, rc_gl_channel_bits(type, true))
    };

    rc_glClearBufferuiv(GL_COLOR, 0, value);
}


// Clear the colour buffer, of a signed integer format of GL type, to colour.
static void rc_gl_clear_color_int(rc_gfx_color colour, GLenum type)
{
    uint32_t bits = rc_gl_channel_bits(type, false);
    GLint value[4] = {
        rc_gl_clear_int(colour.r, bits),
        rc_gl_clear_int(colour.g, bits),
        rc_gl_clear_int(colour.b, bits),
        rc_gl_clear_int(colour.a, bits)
    };

    rc_glClearBufferiv(GL_COLOR, 0, value);
}


void rc_gl_clear_color(rc_gfx_color colour, uint8_t format)
{
    rc_gl_format f = rc_gl_format_of(format);
    GLfloat value[4] = {colour.r, colour.g, colour.b, colour.a};

    rc_glDisable(GL_SCISSOR_TEST);
    rc_glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    switch ((rc_shader_sample)f.sample_type) {
        case RC_SHADER_SAMPLE_FLOAT:
            rc_glClearBufferfv(GL_COLOR, 0, value);
            break;

        case RC_SHADER_SAMPLE_UINT:
            rc_gl_clear_color_uint(colour, f.type);
            break;

        case RC_SHADER_SAMPLE_SINT:
            rc_gl_clear_color_int(colour, f.type);
            break;

        default:
            RC_UNREACHABLE();
    }
}


void rc_gl_clear_depth(float depth)
{
    rc_glDisable(GL_SCISSOR_TEST);
    rc_glDepthMask(GL_TRUE);
    rc_glClearBufferfv(GL_DEPTH, 0, &depth);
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
    RC_ASSERT((desc->usage & ~(uint32_t)RC_GL_TEXTURE_USAGES) == 0);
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

    s->usage = desc->usage ? desc->usage : RC_GFX_TEXTURE_USAGE_RENDER_ATTACHMENT;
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
            s->size = size;
        }

        rc_gl_texture texture = {
            .storage = s->storage,
            .size = {.x = size.x, .y = size.y, .z = 1},
            .mip_level_count = 1,
            .usage = s->usage,
            .format = s->format,
            .twin = s->twin,
            .binding_dimension = RC_GFX_TEXTURE_VIEW_DIMENSION_2D,
            .surface = true
        };

        s->current = rc_genpool_gl_texture_add(&b->textures, texture, &b->arena);
    }

    return s->current;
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
    b->stand_in = rc_gl_make_texture(GL_TEXTURE_2D, GL_RGBA8, rc_vec3i_make(size.x, size.y, 1), 1);
    b->window_framebuffer = rc_gl_framebuffer_for(rc_gl_only_image(b->stand_in), (rc_gl_image) {0});
    return true;
}


// The pixels of the RGBA8 framebuffer bound for reading, size of them, with GL's row 0 first. They
// are read at once, as each read waits for the GPU, which can be a long wait if other programs are
// using it too.
static rc_image rc_gl_read_pixels(rc_vec2i size, rc_arena *arena)
{
    rc_image image = rc_image_make_zero(size, RC_PIXEL_FORMAT_RGBA8, arena);

    // GL leaves no gaps between rows
    RC_ASSERT(image.stride == (uint32_t)size.x * 4);
    rc_glReadPixels(0, 0, size.x, size.y, GL_RGBA, GL_UNSIGNED_BYTE, image.pixels.data);
    return image;
}


rc_image rc_gfx_read_surface(rc_arena *arena)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_texture t = rc_genpool_gl_texture_get(&b->textures, b->surface.current);
    rc_vec2i size = rc_vec2i_make(t.size.x, t.size.y);

    RC_ASSERT(t.format != RC_GFX_TEXTURE_FORMAT_RGBA16_FLOAT);
    if (t.holders[0] == 0) {
        return rc_image_make_zero(size, RC_PIXEL_FORMAT_RGBA8, arena);
    }

    rc_gl_image source = rc_gl_only_image(t.storage.names[rc_gl_holder_of(&t, 0)]);

    // GL's row 0 holds WebGPU's top row, as vertex shaders flip y
    rc_glBindFramebuffer(GL_READ_FRAMEBUFFER, rc_gl_framebuffer_for(source, (rc_gl_image) {0}));

    rc_image image = rc_gl_read_pixels(size, arena);

    // GL holds BGRA as RGBA
    if (rc_gl_format_of(t.format).bgra) {
        rc_gl_swap_red_and_blue(image.pixels.data, image.pixels.num / 4);
    }

    return image;
}


rc_image rc_gfx_read_window(rc_arena *arena)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_arena scratch = b->arena;

    RC_ASSERT(b->stand_in);
    rc_glBindFramebuffer(GL_READ_FRAMEBUFFER, b->window_framebuffer);

    rc_image flipped = rc_gl_read_pixels(b->headless_size, &scratch);
    rc_image image = rc_image_make_zero(b->headless_size, RC_PIXEL_FORMAT_RGBA8, arena);

    // A window's row 0 is at the bottom
    for (int32_t y = 0; y < image.size.y; y++) {
        rc_memcpy(rc_image_row(image, y).data, rc_image_row(flipped, image.size.y - 1 - y).data, image.stride);
    }

    return image;
}
