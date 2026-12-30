// commands.c
//
// The OpenGL ES 3.0 backend's command encoders, render passes and queue. backend.h says how the
// backend fits together.
//
// Encoders record commands rather than calling GL, and submit replays them, so work reaches GL in
// the order WebGPU would run it. What WebGPU validates as commands are encoded is checked as they
// are recorded; whether what they name is still alive is checked again at replay. A submitted
// command array is kept for the next encoder to reuse, so steady frames allocate nothing.

#include "gfx/gl/backend.h"

// ---- encoders ----

// An emptied command array to record into, or a new one if none are spare.
static rc_array_gl_command rc_gl_take_spare_commands(void)
{
    if (rc_array_gl_command_list_is_empty(&rc_gl_the_backend.spare_commands)) {
        return (rc_array_gl_command) {0};
    }

    return rc_array_gl_command_list_pop(&rc_gl_the_backend.spare_commands);
}


rc_gfx_command_encoder rc_gfx_command_encoder_make(void)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_encoder encoder = {.commands = rc_gl_take_spare_commands()};

    RC_ASSERT(b->initialised);
    return rc_genpool_gl_encoder_add(&b->encoders, encoder, &b->arena);
}


// Record command on encoder e.
static void rc_gl_record(rc_gl_encoder *e, rc_gl_command command)
{
    rc_array_gl_command_push(&e->commands, command, &rc_gl_the_backend.arena);
}


// The encoder recording pass, which must be recording one: a render pass is its encoder, seen
// through another type.
static rc_gl_encoder *rc_gl_pass_encoder(rc_gfx_render_pass pass)
{
    rc_gfx_command_encoder encoder = {.index_ = pass.index_, .gen_ = pass.gen_};
    rc_gl_encoder *e = rc_genpool_gl_encoder_at(&rc_gl_the_backend.encoders, encoder);

    RC_ASSERT(e->in_render_pass);
    return e;
}


rc_gfx_command_buffer rc_gfx_command_encoder_finish(rc_gfx_command_encoder encoder)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_encoder e = rc_genpool_gl_encoder_get(&b->encoders, encoder);

    RC_ASSERT(!e.in_render_pass);
    rc_genpool_gl_encoder_remove(&b->encoders, encoder);
    return rc_genpool_gl_command_buffer_add(&b->command_buffers, (rc_gl_command_buffer) {.commands = e.commands}, &b->arena);
}


// ---- render pass attachments ----

// How many colour attachments desc has: those before the first with no view.
static uint32_t rc_gl_color_attachment_count(const rc_gfx_render_pass_desc *desc)
{
    uint32_t count = 0;

    while (count < RC_GFX_MAX_COLOR_ATTACHMENTS && !rc_gfx_texture_is_none(desc->color_attachments[count].view.texture)) {
        count++;
    }

    return count;
}


// True if a render pass can draw to view: one mip of a live texture, seen as a colour format, or
// with depth, a depth format. Framebuffers draw to the first mip only, so far.
static bool rc_gl_attachment_view_is_valid(rc_gfx_texture_view view, bool depth)
{
    rc_genpool_gl_texture *textures = &rc_gl_the_backend.textures;

    if (!rc_genpool_gl_texture_is_valid(textures, view.texture)) {
        return false;
    }

    if (view.mip_level_count != 1 || view.base_mip_level != 0) {
        return false;
    }

    rc_gl_texture t = rc_genpool_gl_texture_get(textures, view.texture);

    return rc_gl_is_view_format_of(view.format, &t) && rc_gl_is_colour_format(view.format) != depth;
}


// The size of the texture a view draws to, whose first mip it is.
static rc_vec2i rc_gl_view_size(rc_gfx_texture_view view)
{
    return rc_genpool_gl_texture_get(&rc_gl_the_backend.textures, view.texture).size;
}


// True if a render pass can draw to attachment, and its ops are ones we know.
static bool rc_gl_color_attachment_is_valid(const rc_gfx_color_attachment *attachment)
{
    if (attachment->load_op > RC_GFX_LOAD_OP_LOAD || attachment->store_op > RC_GFX_STORE_OP_DISCARD) {
        return false;
    }

    return rc_gl_attachment_view_is_valid(attachment->view, false);
}


// True if a render pass can use attachment as its depth attachment, at size like its colour
// attachment's, with ops we know and a clear value WebGPU allows.
static bool rc_gl_depth_attachment_is_valid(const rc_gfx_depth_stencil_attachment *attachment, rc_vec2i size)
{
    if (attachment->depth_load_op > RC_GFX_LOAD_OP_LOAD || attachment->depth_store_op > RC_GFX_STORE_OP_DISCARD) {
        return false;
    }

    if (!(attachment->depth_clear_value >= 0.0f && attachment->depth_clear_value <= 1.0f)) {
        return false;
    }

    return rc_gl_attachment_view_is_valid(attachment->view, true) && rc_vec2i_is_equal(rc_gl_view_size(attachment->view), size);
}


// True if a render pass can draw to desc's attachments: one colour attachment so far, and if there
// is one, a depth attachment of the same size.
static bool rc_gl_render_pass_desc_is_valid(const rc_gfx_render_pass_desc *desc)
{
    if (!desc || rc_gl_color_attachment_count(desc) != 1) {
        return false;
    }

    for (uint32_t i = 1; i < RC_GFX_MAX_COLOR_ATTACHMENTS; i++) {
        if (!rc_gfx_texture_is_none(desc->color_attachments[i].view.texture)) {
            return false;
        }
    }

    if (!rc_gl_color_attachment_is_valid(&desc->color_attachments[0])) {
        return false;
    }

    const rc_gfx_depth_stencil_attachment *depth = &desc->depth_stencil_attachment;
    rc_vec2i size = rc_gl_view_size(desc->color_attachments[0].view);

    return rc_gfx_texture_is_none(depth->view.texture) || rc_gl_depth_attachment_is_valid(depth, size);
}


// The format of view, or NONE if there is no view.
static uint8_t rc_gl_view_format(rc_gfx_texture_view view)
{
    return rc_gfx_texture_is_none(view.texture) ? RC_GFX_TEXTURE_FORMAT_NONE : view.format;
}


// The formats of desc's colour attachments.
static rc_gl_formats rc_gl_attachment_formats(const rc_gfx_render_pass_desc *desc)
{
    rc_gl_formats attachments = {0};

    for (uint32_t i = 0; i < RC_GFX_MAX_COLOR_ATTACHMENTS; i++) {
        attachments.formats[i] = rc_gl_view_format(desc->color_attachments[i].view);
    }

    return attachments;
}


// ---- recording render passes ----

rc_gfx_render_pass rc_gfx_command_encoder_begin_render_pass(rc_gfx_command_encoder encoder, const rc_gfx_render_pass_desc *desc)
{
    rc_gl_encoder *e = rc_genpool_gl_encoder_at(&rc_gl_the_backend.encoders, encoder);

    RC_ASSERT(!e->in_render_pass);
    RC_ASSERT(rc_gl_render_pass_desc_is_valid(desc));
    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_BEGIN_RENDER_PASS, .begin_render_pass = *desc});

    // Nothing set in an earlier pass carries over
    rc_gl_encoder pass = {
        .commands = e->commands,
        .attachments = rc_gl_attachment_formats(desc),
        .depth_format = rc_gl_view_format(desc->depth_stencil_attachment.view),
        .in_render_pass = true
    };

    *e = pass;
    return (rc_gfx_render_pass) {.index_ = encoder.index_, .gen_ = encoder.gen_};
}


void rc_gfx_render_pass_set_pipeline(rc_gfx_render_pass pass, rc_gfx_render_pipeline pipeline)
{
    rc_gl_encoder *e = rc_gl_pass_encoder(pass);
    const rc_gl_pipeline *p = rc_genpool_gl_pipeline_at_const(&rc_gl_the_backend.pipelines, pipeline);

    // The pipeline must draw to just the pass's attachments, in their formats
    for (uint32_t i = 0; i < RC_GFX_MAX_COLOR_ATTACHMENTS; i++) {
        RC_ASSERT(p->targets.formats[i] == e->attachments.formats[i]);
    }

    RC_ASSERT(p->depth_format == e->depth_format);
    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_SET_PIPELINE, .set_pipeline = pipeline});
    e->pipeline = pipeline;
}


void rc_gfx_render_pass_set_bind_group(rc_gfx_render_pass pass, uint32_t index, rc_gfx_bind_group group)
{
    rc_gl_encoder *e = rc_gl_pass_encoder(pass);

    RC_ASSERT(index < RC_GFX_MAX_BIND_GROUPS);
    RC_ASSERT(rc_genpool_gl_bind_group_is_valid(&rc_gl_the_backend.bind_groups, group));

    rc_gl_set_bind_group set = {.group = group, .index = index};

    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_SET_BIND_GROUP, .set_bind_group = set});
    e->bind_groups[index] = group;
}


void rc_gfx_render_pass_set_vertex_buffer(rc_gfx_render_pass pass, uint32_t slot, rc_gfx_buffer buffer, uint32_t offset, uint32_t size)
{
    rc_gl_encoder *e = rc_gl_pass_encoder(pass);
    rc_gl_buffer b = rc_genpool_gl_buffer_get(&rc_gl_the_backend.buffers, buffer);

    RC_ASSERT(slot < RC_GFX_MAX_VERTEX_BUFFERS);
    RC_ASSERT(b.usage & RC_GFX_BUFFER_USAGE_VERTEX);
    RC_ASSERT(offset % 4 == 0 && offset <= b.size);

    uint32_t bound = size ? size : b.size - offset;

    RC_ASSERT(bound <= b.size - offset);

    rc_gl_set_vertex_buffer set = {.range = {.buffer = buffer, .offset = offset, .size = bound}, .slot = slot};

    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_SET_VERTEX_BUFFER, .set_vertex_buffer = set});
    e->vertex_buffers[slot] = set.range;
}


// True if the bind group set at index is one made against the current pipeline's layout for index,
// as a draw needs for every group the pipeline's layout has, empty ones included.
static bool rc_gl_bind_group_fits(const rc_gl_encoder *e, uint32_t index)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    if (!rc_genpool_gl_bind_group_is_valid(&b->bind_groups, e->bind_groups[index])) {
        return false;
    }

    rc_gl_bind_group group = rc_genpool_gl_bind_group_get(&b->bind_groups, e->bind_groups[index]);

    return rc_gfx_render_pipeline_is_equal(group.pipeline, e->pipeline) && group.group == index;
}


// The bytes a draw reads from a buffer laid out as layout, count elements of it from the start:
// (count - 1) elements in, to the end of its last attribute. 0 for no elements.
static uint64_t rc_gl_bytes_read(const rc_gfx_vertex_buffer_layout *layout, uint64_t count)
{
    uint32_t attributes = rc_gl_attribute_count(layout);
    uint32_t extent = 0;

    for (uint32_t i = 0; i < attributes; i++) {
        extent = rc_max_u32(extent, layout->attributes[i].offset + 4 * rc_gl_vertex_components(layout->attributes[i].format));
    }

    return count == 0 ? 0 : (count - 1) * layout->array_stride + extent;
}


// True if every vertex buffer p reads is set, whatever the counts, and a draw of vertex_count
// vertices from first_vertex and instance_count instances reads within what is set, as WebGPU
// checks: up to the first vertex even when it draws none.
static bool rc_gl_vertex_buffers_fit(const rc_gl_encoder *e, const rc_gl_pipeline *p, uint32_t first_vertex, uint32_t vertex_count,
                                     uint32_t instance_count)
{
    for (uint32_t i = 0; i < RC_GFX_MAX_VERTEX_BUFFERS; i++) {
        const rc_gfx_vertex_buffer_layout *layout = &p->vertex.buffers[i];
        bool per_instance = layout->step_mode == RC_GFX_VERTEX_STEP_MODE_INSTANCE;
        uint64_t count = per_instance ? instance_count : (uint64_t)first_vertex + vertex_count;

        if (rc_gl_attribute_count(layout) == 0) {
            continue;
        }

        if (rc_gfx_buffer_is_none(e->vertex_buffers[i].buffer) || rc_gl_bytes_read(layout, count) > e->vertex_buffers[i].size) {
            return false;
        }
    }

    return true;
}


void rc_gfx_render_pass_draw(rc_gfx_render_pass pass, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
                             uint32_t first_instance)
{
    rc_gl_encoder *e = rc_gl_pass_encoder(pass);
    const rc_gl_pipeline *p = rc_genpool_gl_pipeline_at_const(&rc_gl_the_backend.pipelines, e->pipeline);
    rc_gl_draw draw = {
        .vertex_count = (GLsizei)vertex_count,
        .instance_count = (GLsizei)instance_count,
        .first_vertex = (GLint)first_vertex
    };

    for (uint32_t i = 0; i < p->group_count; i++) {
        RC_ASSERT(rc_gl_bind_group_fits(e, i));
    }

    RC_ASSERT(rc_gl_vertex_buffers_fit(e, p, first_vertex, vertex_count, instance_count));

    // GL takes signed counts. A first instance is not supported yet, so asserted.
    RC_ASSERT(vertex_count <= INT32_MAX && instance_count <= INT32_MAX && first_vertex <= INT32_MAX);
    RC_ASSERT(first_instance == 0);
    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_DRAW, .draw = draw});
}


void rc_gfx_render_pass_end(rc_gfx_render_pass pass)
{
    rc_gl_encoder *e = rc_gl_pass_encoder(pass);

    rc_gl_record(e, (rc_gl_command) {.type = RC_GL_COMMAND_TYPE_END_RENDER_PASS});
    e->in_render_pass = false;
}


// ---- replay ----

// What replay has set in the render pass it is in.
typedef struct rc_gl_replay {
    const rc_gfx_render_pass_desc *pass;
    rc_gfx_render_pipeline pipeline;
    GLenum mode;
    rc_gl_buffer_range vertex_buffers[RC_GFX_MAX_VERTEX_BUFFERS];

    // Whether the pipeline's vertex array reads from where the vertex buffers now are
    bool vertex_arrays_set;
} rc_gl_replay;

// What a render pass does to an attachment first: nothing, keeping what it holds; clear it to the
// pass's clear value; or clear it to zeros, where it would keep what is undefined, which in WebGPU
// is zeros.
typedef enum rc_gl_load_action {
    RC_GL_LOAD_ACTION_NONE = 0,
    RC_GL_LOAD_ACTION_CLEAR,
    RC_GL_LOAD_ACTION_ZERO
} rc_gl_load_action;

// What a render pass loading texture with load_op does to it first. Either way, its contents are
// defined from then on.
static rc_gl_load_action rc_gl_load_action_for(rc_gfx_texture texture, uint8_t load_op)
{
    rc_gl_texture *t = rc_genpool_gl_texture_at(&rc_gl_the_backend.textures, texture);
    bool defined = t->defined;

    t->defined = true;
    if (load_op != RC_GFX_LOAD_OP_LOAD) {
        return RC_GL_LOAD_ACTION_CLEAR;
    }

    return defined ? RC_GL_LOAD_ACTION_NONE : RC_GL_LOAD_ACTION_ZERO;
}


// Make the colour attachment ready to draw to.
static void rc_gl_load_color(const rc_gfx_color_attachment *attachment)
{
    rc_gl_load_action action = rc_gl_load_action_for(attachment->view.texture, attachment->load_op);

    if (action != RC_GL_LOAD_ACTION_NONE) {
        rc_gl_clear_color(action == RC_GL_LOAD_ACTION_CLEAR ? attachment->clear_value : (rc_gfx_color) {0});
    }
}


// Make the depth attachment ready to draw to.
static void rc_gl_load_depth(const rc_gfx_depth_stencil_attachment *attachment)
{
    rc_gl_load_action action = rc_gl_load_action_for(attachment->view.texture, attachment->depth_load_op);

    if (action != RC_GL_LOAD_ACTION_NONE) {
        rc_gl_clear_depth(action == RC_GL_LOAD_ACTION_CLEAR ? attachment->depth_clear_value : 0.0f);
    }
}


// Start a render pass: bind its framebuffer, load its attachments, and as in WebGPU, have the
// viewport cover them and nothing scissored.
static void rc_gl_begin_render_pass(rc_gl_replay *r, const rc_gfx_render_pass_desc *desc)
{
    const rc_gfx_color_attachment *color = &desc->color_attachments[0];
    const rc_gfx_depth_stencil_attachment *depth = &desc->depth_stencil_attachment;
    bool has_depth = !rc_gfx_texture_is_none(depth->view.texture);

    // A texture released, or a surface texture presented, since the pass was recorded
    RC_ASSERT(rc_gl_render_pass_desc_is_valid(desc));

    // Each attachment's contents are wanted in the GL texture for its view's format only if the
    // pass loads them
    GLuint color_name = rc_gl_texture_name_for(color->view.texture, color->view.format, color->load_op == RC_GFX_LOAD_OP_LOAD);
    bool keep_depth = depth->depth_load_op == RC_GFX_LOAD_OP_LOAD;
    GLuint depth_name = has_depth ? rc_gl_texture_name_for(depth->view.texture, depth->view.format, keep_depth) : 0;
    rc_vec2i size = rc_gl_view_size(color->view);

    rc_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, rc_gl_framebuffer_for(color_name, depth_name));
    rc_gl_load_color(color);
    if (has_depth) {
        rc_gl_load_depth(depth);
    }

    rc_glDisable(GL_SCISSOR_TEST);
    rc_glViewport(0, 0, size.x, size.y);
    *r = (rc_gl_replay) {.pass = desc};
}


// Draw with pipeline from now on.
static void rc_gl_set_pipeline(rc_gl_replay *r, rc_gfx_render_pipeline pipeline)
{
    // A pipeline released since it was recorded is caught here
    rc_gl_pipeline p = rc_genpool_gl_pipeline_get(&rc_gl_the_backend.pipelines, pipeline);

    rc_glUseProgram(p.program);
    rc_glBindVertexArray(p.vertex_array);
    rc_glFrontFace(p.front_face);
    if (p.cull_face) {
        rc_glEnable(GL_CULL_FACE);
        rc_glCullFace(p.cull_face);
    }
    else {
        rc_glDisable(GL_CULL_FACE);
    }

    if (p.depth_func) {
        rc_glEnable(GL_DEPTH_TEST);
        rc_glDepthFunc(p.depth_func);
        rc_glDepthMask(p.depth_write);
    }
    else {
        rc_glDisable(GL_DEPTH_TEST);
    }

    r->pipeline = pipeline;
    r->mode = p.mode;
    r->vertex_arrays_set = false;
}


// Bind group's buffers at their binding points.
static void rc_gl_replay_set_bind_group(rc_gl_set_bind_group set)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    // A bind group released since it was recorded is caught here, and its buffers below
    rc_gl_bind_group group = rc_genpool_gl_bind_group_get(&b->bind_groups, set.group);

    for (uint32_t i = 0; i < group.binding_count; i++) {
        rc_gl_binding binding = group.bindings[i];
        rc_gl_buffer buffer = rc_genpool_gl_buffer_get(&b->buffers, binding.range.buffer);

        // WebGPU refuses to submit work that uses a buffer still mapped
        RC_ASSERT(!buffer.mapping.contents.data);
        rc_glBindBufferRange(GL_UNIFORM_BUFFER, binding.point, buffer.name, (GLintptr)binding.range.offset, (GLsizeiptr)binding.range.size);
    }
}


// Point the attributes of the pipeline's vertex array at the vertex buffers set.
static void rc_gl_set_vertex_arrays(rc_gl_replay *r)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_pipeline p = rc_genpool_gl_pipeline_get(&b->pipelines, r->pipeline);

    for (uint32_t i = 0; i < RC_GFX_MAX_VERTEX_BUFFERS; i++) {
        const rc_gfx_vertex_buffer_layout *layout = &p.vertex.buffers[i];
        uint32_t attributes = rc_gl_attribute_count(layout);

        if (attributes == 0) {
            continue;
        }

        // A buffer released since it was recorded is caught here. WebGPU refuses to submit work
        // that uses a buffer still mapped.
        rc_gl_buffer buffer = rc_genpool_gl_buffer_get(&b->buffers, r->vertex_buffers[i].buffer);

        RC_ASSERT(!buffer.mapping.contents.data);
        rc_glBindBuffer(GL_ARRAY_BUFFER, buffer.name);
        for (uint32_t a = 0; a < attributes; a++) {
            rc_gfx_vertex_attribute attribute = layout->attributes[a];
            GLint components = (GLint)rc_gl_vertex_components(attribute.format);
            uintptr_t offset = (uintptr_t)r->vertex_buffers[i].offset + attribute.offset;

            rc_glVertexAttribPointer(attribute.shader_location, components, GL_FLOAT, GL_FALSE, (GLsizei)layout->array_stride,
                                     (const void *)offset);
        }
    }

    r->vertex_arrays_set = true;
}


// Draw, first pointing the vertex array at the vertex buffers if either has changed.
static void rc_gl_replay_draw(rc_gl_replay *r, rc_gl_draw draw)
{
    if (!r->vertex_arrays_set) {
        rc_gl_set_vertex_arrays(r);
    }

    rc_glDrawArraysInstanced(r->mode, draw.first_vertex, draw.vertex_count, draw.instance_count);
}


// End a render pass: let GL drop the attachments it need not keep, after which they
// read as zeros again.
static void rc_gl_end_render_pass(const rc_gfx_render_pass_desc *desc)
{
    rc_genpool_gl_texture *textures = &rc_gl_the_backend.textures;
    const rc_gfx_depth_stencil_attachment *depth = &desc->depth_stencil_attachment;

    if (desc->color_attachments[0].store_op == RC_GFX_STORE_OP_DISCARD) {
        GLenum attachment = GL_COLOR_ATTACHMENT0;

        rc_glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &attachment);
        rc_genpool_gl_texture_at(textures, desc->color_attachments[0].view.texture)->defined = false;
    }

    if (!rc_gfx_texture_is_none(depth->view.texture) && depth->depth_store_op == RC_GFX_STORE_OP_DISCARD) {
        GLenum attachment = GL_DEPTH_ATTACHMENT;

        rc_glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &attachment);
        rc_genpool_gl_texture_at(textures, depth->view.texture)->defined = false;
    }
}


// Make the GL call one command stands for.
static void rc_gl_replay_command(rc_gl_replay *r, const rc_gl_command *command)
{
    switch ((rc_gl_command_type)command->type) {
        case RC_GL_COMMAND_TYPE_BEGIN_RENDER_PASS:
            rc_gl_begin_render_pass(r, &command->begin_render_pass);
            break;

        case RC_GL_COMMAND_TYPE_SET_PIPELINE:
            rc_gl_set_pipeline(r, command->set_pipeline);
            break;

        case RC_GL_COMMAND_TYPE_SET_BIND_GROUP:
            rc_gl_replay_set_bind_group(command->set_bind_group);
            break;

        case RC_GL_COMMAND_TYPE_SET_VERTEX_BUFFER:
            r->vertex_buffers[command->set_vertex_buffer.slot] = command->set_vertex_buffer.range;
            r->vertex_arrays_set = false;
            break;

        case RC_GL_COMMAND_TYPE_DRAW:
            rc_gl_replay_draw(r, command->draw);
            break;

        case RC_GL_COMMAND_TYPE_END_RENDER_PASS:
            RC_ASSERT(r->pass);
            rc_gl_end_render_pass(r->pass);
            *r = (rc_gl_replay) {0};
            break;

        default:
            RC_UNREACHABLE();
    }
}


// ---- the queue ----

void rc_gfx_queue_submit(rc_gfx_command_buffer commands)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_array_gl_command recorded = rc_genpool_gl_command_buffer_get(&b->command_buffers, commands).commands;
    rc_gl_replay replay = {0};

    rc_genpool_gl_command_buffer_remove(&b->command_buffers, commands);
    for (uint32_t i = 0; i < recorded.num; i++) {
        rc_gl_replay_command(&replay, rc_array_gl_command_at(&recorded, i));
    }

    // Asking GL for errors can stall it, so only debug builds do
#ifndef NDEBUG
    rc_gl_report_errors(RC_STR("rc_gfx_queue_submit"));
#endif

    // Keep the array for the next encoder
    rc_array_gl_command_reset(&recorded);
    rc_array_gl_command_list_push(&b->spare_commands, recorded, &b->arena);
}
