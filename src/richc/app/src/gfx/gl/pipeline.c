// pipeline.c
//
// The OpenGL ES 3.0 backend's shader modules, render pipelines, their 'auto' layouts, and bind
// groups. backend.h says how the backend fits together.
//
// A pipeline's layout comes from the bindings its two entry points use. Binding points come from
// the layout, not the program: group g's uniform buffers take points from
// RC_GL_UNIFORM_BUFFERS_PER_GROUP * g on, in binding order. So a bind group knows its points
// without its pipeline, and set_bind_group is glBindBufferRange calls.

#include "gfx/gl/backend.h"
#include "richc/print.h"

// ---- shader modules ----

rc_gfx_shader_module rc_gfx_shader_module_make(const rc_gfx_shader_module_desc *desc)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    RC_ASSERT(b->initialised);
    RC_ASSERT(desc && desc->package);

    // Every program we compile is GLSL ES 3.00, so the package must have it
    RC_ASSERT(desc->package->targets & RC_SHADER_TARGET_BIT(GLSL_ES300));
    return rc_genpool_gl_shader_module_add(&b->shader_modules, (rc_gl_shader_module) {.package = desc->package}, &b->arena);
}


void rc_gfx_shader_module_release(rc_gfx_shader_module module)
{
    rc_genpool_gl_shader_module_remove(&rc_gl_the_backend.shader_modules, module);
}


// ---- entry points ----

// An entry point a pipeline runs, and the package it is from, whose bindings its slots index.
typedef struct rc_gl_stage {
    const rc_shader_package *package;
    rc_shader_entry_point entry;
    rc_shader_program program;  // its GLSL ES 3.00 program
} rc_gl_stage;

// The index of package's only entry point for stage, or RC_INDEX_NONE if it has none or several.
static uint32_t rc_gl_only_entry_point(const rc_shader_package *package, rc_shader_stage stage)
{
    uint32_t found = RC_INDEX_NONE;

    for (uint32_t i = 0; i < package->entry_points.num; i++) {
        if (rc_view_shader_entry_point_get(package->entry_points, i).stage != stage) {
            continue;
        }

        if (found != RC_INDEX_NONE) {
            return RC_INDEX_NONE;
        }

        found = i;
    }

    return found;
}


// The stage a pipeline names: the entry point called name in module's package, or with name
// empty, its only one for stage.
static rc_gl_stage rc_gl_stage_of(rc_gfx_shader_module module, rc_str name, rc_shader_stage stage)
{
    const rc_shader_package *package = rc_genpool_gl_shader_module_get(&rc_gl_the_backend.shader_modules, module).package;
    uint32_t index = rc_str_is_empty(name) ? rc_gl_only_entry_point(package, stage) : rc_shader_package_find(*package, name);

    RC_ASSERT(index != RC_INDEX_NONE);

    rc_shader_entry_point entry = rc_view_shader_entry_point_get(package->entry_points, index);

    RC_ASSERT(entry.stage == stage);
    return (rc_gl_stage) {
        .package = package,
        .entry = entry,
        .program = rc_shader_entry_point_program(entry, RC_SHADER_TARGET_GLSL_ES300)
    };
}


// ---- programs ----

// Print what GL says went wrong in step (compiling or linking) for what, as log_length bytes from
// get_log.
static void rc_gl_report_log(rc_str what, rc_str step, GLint log_length, void (*get_log)(GLuint, GLsizei, GLsizei *, GLchar *), GLuint name)
{
    rc_arena scratch = rc_gl_the_backend.arena;
    uint32_t capacity = log_length > 0 ? (uint32_t)log_length : 1;
    GLchar *log = rc_arena_alloc(&scratch, capacity);
    GLsizei length = 0;
    rc_mstr message = rc_mstr_from_str(what, 64, &scratch);

    log[0] = 0;
    get_log(name, (GLsizei)capacity, &length, log);
    rc_mstr_append(&message, RC_STR(": "), &scratch);
    rc_mstr_append(&message, step, &scratch);
    rc_mstr_append(&message, RC_STR(" failed:\n"), &scratch);
    rc_mstr_append(&message, rc_str_from_ptr(log, (uint32_t)length), &scratch);
    rc_mstr_append_char(&message, '\n', &scratch);
    rc_print_err(message.view);
}


// A compiled GL shader of type from code, for what.
static GLuint rc_gl_compile(rc_str code, GLenum type, rc_str what)
{
    const GLchar *text = code.data;
    GLint length = (GLint)code.len;
    GLuint shader = rc_glCreateShader(type);
    GLint compiled = GL_FALSE;

    rc_glShaderSource(shader, 1, &text, &length);
    rc_glCompileShader(shader);
    rc_glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        GLint log_length = 0;

        rc_glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &log_length);
        rc_gl_report_log(what, RC_STR("compiling"), log_length, rc_glGetShaderInfoLog, shader);
    }

    RC_ASSERT(compiled);
    return shader;
}


GLuint rc_gl_program_make(rc_str vertex, rc_str fragment, rc_str what)
{
    GLuint vertex_shader = rc_gl_compile(vertex, GL_VERTEX_SHADER, what);
    GLuint fragment_shader = rc_gl_compile(fragment, GL_FRAGMENT_SHADER, what);
    GLuint program = rc_glCreateProgram();
    GLint linked = GL_FALSE;

    rc_glAttachShader(program, vertex_shader);
    rc_glAttachShader(program, fragment_shader);
    rc_glLinkProgram(program);
    rc_glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        GLint log_length = 0;

        rc_glGetProgramiv(program, GL_INFO_LOG_LENGTH, &log_length);
        rc_gl_report_log(what, RC_STR("linking"), log_length, rc_glGetProgramInfoLog, program);
    }

    RC_ASSERT(linked);

    // The program keeps what it needs of them
    rc_glDetachShader(program, vertex_shader);
    rc_glDetachShader(program, fragment_shader);
    rc_glDeleteShader(vertex_shader);
    rc_glDeleteShader(fragment_shader);
    return program;
}


// stage's GLSL.
static rc_str rc_gl_stage_code(rc_gl_stage stage)
{
    return rc_str_from_ptr((const char *)stage.program.code.data, stage.program.code.num);
}


// ---- 'auto' layouts ----

// A pipeline's layout, before its groups are made into bind group layouts.
typedef struct rc_gl_layout {
    rc_gl_layout_entry groups[RC_GFX_MAX_BIND_GROUPS][RC_GFX_MAX_BIND_GROUP_ENTRIES];
} rc_gl_layout;

// How many entries a group's list has: those before the first with no type.
static uint32_t rc_gl_entry_count(const rc_gl_layout_entry *entries)
{
    uint32_t count = 0;

    while (count < RC_GFX_MAX_BIND_GROUP_ENTRIES && entries[count].type != RC_SHADER_BINDING_TYPE_NONE) {
        count++;
    }

    return count;
}


// The least size a uniform buffer binding needs: what the shader reads, rounded up to 16 bytes. GL
// pads a std140 block to 16, and WebGL refuses to draw with a smaller range bound, so a smaller
// binding fails on every backend alike.
static uint32_t rc_gl_uniform_min_size(uint32_t min_size)
{
    return (min_size + 15u) & ~15u;
}


// Add binding to its group in layout, in binding order, or if a stage before added it, merge it:
// the two must agree on its type, and its least size is the larger of theirs.
static void rc_gl_add_binding(rc_gl_layout *layout, rc_shader_binding binding)
{
    RC_ASSERT(binding.group < RC_GFX_MAX_BIND_GROUPS);

    rc_gl_layout_entry *entries = layout->groups[binding.group];
    uint32_t count = rc_gl_entry_count(entries);
    uint32_t min_size = rc_gl_uniform_min_size(binding.min_size);
    uint32_t at = 0;

    while (at < count && entries[at].binding < binding.binding) {
        at++;
    }

    if (at < count && entries[at].binding == binding.binding) {
        RC_ASSERT(entries[at].type == binding.type);
        entries[at].min_size = rc_max_u32(entries[at].min_size, min_size);
        return;
    }

    RC_ASSERT(count < RC_GFX_MAX_BIND_GROUP_ENTRIES);
    for (uint32_t i = count; i > at; i--) {
        entries[i] = entries[i - 1];
    }

    entries[at] = (rc_gl_layout_entry) {.min_size = min_size, .binding = binding.binding, .type = binding.type};
}


// Add the bindings stage's program uses to layout. Only uniform buffers can be bound so far.
static void rc_gl_add_stage_bindings(rc_gl_layout *layout, rc_gl_stage stage)
{
    for (uint32_t i = 0; i < stage.program.slots.num; i++) {
        rc_shader_slot slot = rc_view_shader_slot_get(stage.program.slots, i);
        rc_shader_binding binding = rc_view_shader_binding_get(stage.package->bindings, slot.binding);

        RC_ASSERT(binding.type == RC_SHADER_BINDING_TYPE_UNIFORM_BUFFER && slot.sampler == RC_SHADER_NONE);
        rc_gl_add_binding(layout, binding);
    }
}


// Give each binding in layout its GL binding point: group g's uniform buffers in binding order from
// RC_GL_UNIFORM_BUFFERS_PER_GROUP * g.
static void rc_gl_assign_points(rc_gl_layout *layout)
{
    for (uint32_t g = 0; g < RC_GFX_MAX_BIND_GROUPS; g++) {
        uint32_t count = rc_gl_entry_count(layout->groups[g]);

        RC_ASSERT(count <= RC_GL_UNIFORM_BUFFERS_PER_GROUP);
        for (uint32_t i = 0; i < count; i++) {
            layout->groups[g][i].point = (uint8_t)(RC_GL_UNIFORM_BUFFERS_PER_GROUP * g + i);
        }
    }
}


// The layout of the bindings the vertex and fragment stages use, with their binding points.
static rc_gl_layout rc_gl_auto_layout(rc_gl_stage vertex, rc_gl_stage fragment)
{
    rc_gl_layout layout = {0};

    rc_gl_add_stage_bindings(&layout, vertex);
    rc_gl_add_stage_bindings(&layout, fragment);
    rc_gl_assign_points(&layout);
    return layout;
}


// The binding point layout gives binding in group.
static uint8_t rc_gl_point_of(const rc_gl_layout *layout, uint32_t group, uint32_t binding)
{
    const rc_gl_layout_entry *entries = layout->groups[group];
    uint32_t count = rc_gl_entry_count(entries);

    for (uint32_t i = 0; i < count; i++) {
        if (entries[i].binding == binding) {
            return entries[i].point;
        }
    }

    RC_UNREACHABLE();
}


// Point each uniform block stage's program declares in program at its binding point in layout.
// A block the linker found unused has no index, and needs no point.
static void rc_gl_bind_blocks(GLuint program, rc_gl_stage stage, const rc_gl_layout *layout)
{
    for (uint32_t i = 0; i < stage.program.slots.num; i++) {
        rc_shader_slot slot = rc_view_shader_slot_get(stage.program.slots, i);
        rc_shader_binding binding = rc_view_shader_binding_get(stage.package->bindings, slot.binding);
        char name[64];

        RC_ASSERT(slot.name.len < sizeof(name));

        GLuint block = rc_glGetUniformBlockIndex(program, rc_str_as_cstr(slot.name, name, sizeof(name)));

        if (block != GL_INVALID_INDEX) {
            rc_glUniformBlockBinding(program, block, rc_gl_point_of(layout, binding.group, binding.binding));
        }
    }
}


// Bind group layouts for each group of layout that the pipeline has, owned by pipeline.
static void rc_gl_make_bind_group_layouts(rc_gl_pipeline *p, rc_gfx_render_pipeline pipeline, const rc_gl_layout *layout)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    for (uint32_t g = 0; g < p->group_count; g++) {
        rc_gl_bind_group_layout group = {.pipeline = pipeline, .group = g};

        rc_memcpy(group.entries, layout->groups[g], sizeof(group.entries));
        p->layouts[g] = rc_genpool_gl_bind_group_layout_add(&b->layouts, group, &b->arena);
    }
}


// ---- render pipelines ----

// The GL draw mode for an rc_gfx_primitive_topology.
static GLenum rc_gl_mode(uint8_t topology)
{
    switch ((rc_gfx_primitive_topology)topology) {
        case RC_GFX_PRIMITIVE_TOPOLOGY_POINT_LIST:
            return GL_POINTS;
        case RC_GFX_PRIMITIVE_TOPOLOGY_LINE_LIST:
            return GL_LINES;
        case RC_GFX_PRIMITIVE_TOPOLOGY_LINE_STRIP:
            return GL_LINE_STRIP;
        case RC_GFX_PRIMITIVE_TOPOLOGY_NONE:
        case RC_GFX_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
            return GL_TRIANGLES;
        case RC_GFX_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP:
            return GL_TRIANGLE_STRIP;
        default:
            RC_UNREACHABLE();
    }
}


// GL's front face for an rc_gfx_front_face. The vertex shaders flip y, which turns each triangle's
// winding over, so GL's is the other way round.
static GLenum rc_gl_front_face(uint8_t front_face)
{
    switch ((rc_gfx_front_face)front_face) {
        case RC_GFX_FRONT_FACE_NONE:
        case RC_GFX_FRONT_FACE_CCW:
            return GL_CW;
        case RC_GFX_FRONT_FACE_CW:
            return GL_CCW;
        default:
            RC_UNREACHABLE();
    }
}


// GL's face to cull for an rc_gfx_cull_mode, or 0 to cull none.
static GLenum rc_gl_cull_face(uint8_t cull_mode)
{
    switch ((rc_gfx_cull_mode)cull_mode) {
        case RC_GFX_CULL_MODE_NONE:
            return 0;
        case RC_GFX_CULL_MODE_FRONT:
            return GL_FRONT;
        case RC_GFX_CULL_MODE_BACK:
            return GL_BACK;
        default:
            RC_UNREACHABLE();
    }
}


// GL's depth function for an rc_gfx_compare_function, which a depth test needs.
static GLenum rc_gl_depth_func(uint8_t compare)
{
    switch ((rc_gfx_compare_function)compare) {
        case RC_GFX_COMPARE_FUNCTION_NEVER:
            return GL_NEVER;
        case RC_GFX_COMPARE_FUNCTION_LESS:
            return GL_LESS;
        case RC_GFX_COMPARE_FUNCTION_EQUAL:
            return GL_EQUAL;
        case RC_GFX_COMPARE_FUNCTION_LESS_EQUAL:
            return GL_LEQUAL;
        case RC_GFX_COMPARE_FUNCTION_GREATER:
            return GL_GREATER;
        case RC_GFX_COMPARE_FUNCTION_NOT_EQUAL:
            return GL_NOTEQUAL;
        case RC_GFX_COMPARE_FUNCTION_GREATER_EQUAL:
            return GL_GEQUAL;
        case RC_GFX_COMPARE_FUNCTION_ALWAYS:
            return GL_ALWAYS;
        default:
            RC_UNREACHABLE();
    }
}


// True if fragment writes a float colour at location, as a target of a UNORM format needs.
static bool rc_gl_has_float_output(rc_shader_entry_point fragment, uint32_t location)
{
    for (uint32_t i = 0; i < fragment.outputs.num; i++) {
        rc_shader_location output = rc_view_shader_location_get(fragment.outputs, i);

        if (output.location == location) {
            return output.format >= RC_SHADER_FORMAT_FLOAT32 && output.format <= RC_SHADER_FORMAT_FLOAT32X4;
        }
    }

    return false;
}


// The formats of desc's colour targets, checking that the list has no gaps, that each is one we can
// draw to, and that fragment writes a colour of the right type for each.
static rc_gl_formats rc_gl_target_formats(const rc_gfx_fragment_state *desc, rc_shader_entry_point fragment)
{
    rc_gl_formats targets = {0};
    bool ended = false;

    for (uint32_t i = 0; i < RC_GFX_MAX_COLOR_ATTACHMENTS; i++) {
        uint8_t format = desc->targets[i].format;

        ended = ended || format == RC_GFX_TEXTURE_FORMAT_NONE;
        RC_ASSERT(!ended || format == RC_GFX_TEXTURE_FORMAT_NONE);
        RC_ASSERT(ended || (rc_gl_is_colour_format(format) && rc_gl_has_float_output(fragment, i)));
        targets.formats[i] = format;
    }

    return targets;
}


// ---- vertex input ----

// Check that one buffer layout is one WebGPU allows and WebGL can read: a stride that is a multiple
// of 4, no more than WebGL's 255 (and not 0, which reads one element for every vertex and has no GL
// equivalent), and attributes within it, each at a multiple of 4 and at a location no other has,
// marked in used.
static void rc_gl_check_buffer_layout(const rc_gfx_vertex_buffer_layout *layout, bool *used)
{
    uint32_t count = rc_gl_attribute_count(layout);

    RC_ASSERT(layout->array_stride > 0 && layout->array_stride % 4 == 0 && layout->array_stride <= RC_GL_MAX_VERTEX_STRIDE);
    RC_ASSERT(layout->step_mode <= RC_GFX_VERTEX_STEP_MODE_INSTANCE);
    for (uint32_t i = 0; i < count; i++) {
        rc_gfx_vertex_attribute a = layout->attributes[i];

        RC_ASSERT(a.shader_location < RC_GFX_MAX_VERTEX_ATTRIBUTES && !used[a.shader_location]);
        RC_ASSERT(a.offset % 4 == 0 && a.offset + 4 * rc_gl_vertex_components(a.format) <= layout->array_stride);
        used[a.shader_location] = true;
    }

    for (uint32_t i = count; i < RC_GFX_MAX_VERTEX_ATTRIBUTES; i++) {
        RC_ASSERT(layout->attributes[i].format == RC_GFX_VERTEX_FORMAT_NONE);
    }
}


// Check desc's vertex buffers, and that they feed every input vertex reads with floats. Buffers
// with no attributes may sit between others, as WebGPU allows.
static void rc_gl_check_vertex_input(const rc_gfx_vertex_state *desc, rc_shader_entry_point vertex)
{
    bool used[RC_GFX_MAX_VERTEX_ATTRIBUTES] = {0};

    for (uint32_t i = 0; i < RC_GFX_MAX_VERTEX_BUFFERS; i++) {
        if (rc_gl_attribute_count(&desc->buffers[i]) > 0) {
            rc_gl_check_buffer_layout(&desc->buffers[i], used);
        }
    }

    for (uint32_t i = 0; i < vertex.inputs.num; i++) {
        rc_shader_location input = rc_view_shader_location_get(vertex.inputs, i);

        RC_ASSERT(input.location < RC_GFX_MAX_VERTEX_ATTRIBUTES && used[input.location]);
        RC_ASSERT(input.format >= RC_SHADER_FORMAT_FLOAT32 && input.format <= RC_SHADER_FORMAT_FLOAT32X4);
    }
}


// A new GL vertex array, with an array for each attribute in buffers, stepping per instance where
// its buffer does. Where they read from is set at draws, once the vertex buffers are known.
static GLuint rc_gl_make_vertex_array(const rc_gfx_vertex_buffer_layout *buffers)
{
    GLuint vertex_array = 0;

    rc_glGenVertexArrays(1, &vertex_array);
    rc_glBindVertexArray(vertex_array);
    for (uint32_t i = 0; i < RC_GFX_MAX_VERTEX_BUFFERS; i++) {
        uint32_t count = rc_gl_attribute_count(&buffers[i]);
        GLuint divisor = buffers[i].step_mode == RC_GFX_VERTEX_STEP_MODE_INSTANCE ? 1 : 0;

        for (uint32_t a = 0; a < count; a++) {
            rc_glEnableVertexAttribArray(buffers[i].attributes[a].shader_location);
            rc_glVertexAttribDivisor(buffers[i].attributes[a].shader_location, divisor);
        }
    }

    rc_glBindVertexArray(0);
    return vertex_array;
}


// The vertex buffer layouts of desc.
static rc_gl_vertex_layouts rc_gl_vertex_layouts_of(const rc_gfx_vertex_state *desc)
{
    rc_gl_vertex_layouts layouts;

    rc_memcpy(layouts.buffers, desc->buffers, sizeof(layouts.buffers));
    return layouts;
}


// How many groups a pipeline with layout has: up to the last with a binding in it. WebGPU's 'auto'
// layout has every group below that one too, empty or not.
static uint32_t rc_gl_group_count(const rc_gl_layout *layout)
{
    uint32_t count = 0;

    for (uint32_t g = 0; g < RC_GFX_MAX_BIND_GROUPS; g++) {
        if (layout->groups[g][0].type != RC_SHADER_BINDING_TYPE_NONE) {
            count = g + 1;
        }
    }

    return count;
}


// The GL program for vertex and fragment, with its uniform blocks pointed at layout's points.
static GLuint rc_gl_make_program(rc_gl_stage vertex, rc_gl_stage fragment, const rc_gl_layout *layout)
{
    GLuint program = rc_gl_program_make(rc_gl_stage_code(vertex), rc_gl_stage_code(fragment), RC_STR("rc_gfx_render_pipeline_make"));

    rc_gl_bind_blocks(program, vertex, layout);
    rc_gl_bind_blocks(program, fragment, layout);
    return program;
}


// Check desc's depth test, which needs a depth format and a compare function, or neither.
static void rc_gl_check_depth_stencil(const rc_gfx_depth_stencil_state *desc)
{
    if (desc->format == RC_GFX_TEXTURE_FORMAT_NONE) {
        RC_ASSERT(desc->depth_compare == RC_GFX_COMPARE_FUNCTION_NONE && !desc->depth_write_enabled);
        return;
    }

    RC_ASSERT(desc->format == RC_GFX_TEXTURE_FORMAT_DEPTH24_PLUS);
    RC_ASSERT(desc->depth_compare != RC_GFX_COMPARE_FUNCTION_NONE);
}


rc_gfx_render_pipeline rc_gfx_render_pipeline_make(const rc_gfx_render_pipeline_desc *desc)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    RC_ASSERT(b->initialised);
    RC_ASSERT(desc);

    rc_gl_stage vertex = rc_gl_stage_of(desc->vertex.module, desc->vertex.entry_point, RC_SHADER_STAGE_VERTEX);
    rc_gl_stage fragment = rc_gl_stage_of(desc->fragment.module, desc->fragment.entry_point, RC_SHADER_STAGE_FRAGMENT);
    rc_gl_layout layout = rc_gl_auto_layout(vertex, fragment);
    bool depth = desc->depth_stencil.format != RC_GFX_TEXTURE_FORMAT_NONE;

    rc_gl_check_vertex_input(&desc->vertex, vertex.entry);
    rc_gl_check_depth_stencil(&desc->depth_stencil);

    rc_gl_pipeline p = {
        .program = rc_gl_make_program(vertex, fragment, &layout),
        .vertex_array = rc_gl_make_vertex_array(desc->vertex.buffers),
        .mode = rc_gl_mode(desc->primitive.topology),
        .front_face = rc_gl_front_face(desc->primitive.front_face),
        .cull_face = rc_gl_cull_face(desc->primitive.cull_mode),
        .depth_func = depth ? rc_gl_depth_func(desc->depth_stencil.depth_compare) : 0,
        .depth_write = desc->depth_stencil.depth_write_enabled ? GL_TRUE : GL_FALSE,
        .targets = rc_gl_target_formats(&desc->fragment, fragment.entry),
        .depth_format = desc->depth_stencil.format,
        .vertex = rc_gl_vertex_layouts_of(&desc->vertex),
        .group_count = rc_gl_group_count(&layout)
    };

    // The layouts name the pipeline, so they are made once it has a handle
    rc_gfx_render_pipeline pipeline = rc_genpool_gl_pipeline_add(&b->pipelines, p, &b->arena);

    rc_gl_make_bind_group_layouts(rc_genpool_gl_pipeline_at(&b->pipelines, pipeline), pipeline, &layout);
    return pipeline;
}


void rc_gfx_render_pipeline_release(rc_gfx_render_pipeline pipeline)
{
    rc_gl_backend *b = &rc_gl_the_backend;
    rc_gl_pipeline p = rc_genpool_gl_pipeline_get(&b->pipelines, pipeline);

    for (uint32_t g = 0; g < p.group_count; g++) {
        rc_genpool_gl_bind_group_layout_remove(&b->layouts, p.layouts[g]);
    }

    rc_glDeleteProgram(p.program);
    rc_glDeleteVertexArrays(1, &p.vertex_array);
    rc_genpool_gl_pipeline_remove(&b->pipelines, pipeline);
}


rc_gfx_bind_group_layout rc_gfx_render_pipeline_bind_group_layout(rc_gfx_render_pipeline pipeline, uint32_t index)
{
    rc_gl_pipeline p = rc_genpool_gl_pipeline_get(&rc_gl_the_backend.pipelines, pipeline);

    // As in WebGPU, only the groups the layout has
    RC_ASSERT(index < p.group_count);
    return p.layouts[index];
}


// ---- bind groups ----

// The entry of desc that binds binding, which there must be one of. Its list ends at its first
// entry with no buffer.
static const rc_gfx_bind_group_entry *rc_gl_entry_for(const rc_gfx_bind_group_desc *desc, uint32_t binding)
{
    const rc_gfx_bind_group_entry *found = NULL;

    for (uint32_t i = 0; i < RC_GFX_MAX_BIND_GROUP_ENTRIES && !rc_gfx_buffer_is_none(desc->entries[i].resource.buffer); i++) {
        if (desc->entries[i].binding == binding) {
            RC_ASSERT(!found);
            found = &desc->entries[i];
        }
    }

    RC_ASSERT(found);
    return found;
}


// What a bind group binds for layout's entry, from entry: a range of a uniform buffer, at a
// multiple of 256, no smaller than the binding needs and no larger than GL ES allows.
static rc_gl_binding rc_gl_binding_of(rc_gl_layout_entry layout, const rc_gfx_bind_group_entry *entry)
{
    rc_gfx_binding_resource r = entry->resource;
    rc_gl_buffer buffer = rc_genpool_gl_buffer_get(&rc_gl_the_backend.buffers, r.buffer);

    RC_ASSERT(buffer.usage & RC_GFX_BUFFER_USAGE_UNIFORM);
    RC_ASSERT(r.offset % RC_GL_UNIFORM_OFFSET_ALIGNMENT == 0 && r.offset <= buffer.size);

    uint32_t size = r.size ? r.size : buffer.size - r.offset;

    RC_ASSERT(size <= buffer.size - r.offset);
    RC_ASSERT(size >= layout.min_size && size <= RC_GL_MAX_UNIFORM_BINDING_SIZE);
    return (rc_gl_binding) {.range = {.buffer = r.buffer, .offset = r.offset, .size = size}, .point = layout.point};
}


// How many entries desc has: those before the first with no buffer.
static uint32_t rc_gl_bind_group_entry_count(const rc_gfx_bind_group_desc *desc)
{
    uint32_t count = 0;

    while (count < RC_GFX_MAX_BIND_GROUP_ENTRIES && !rc_gfx_buffer_is_none(desc->entries[count].resource.buffer)) {
        count++;
    }

    return count;
}


rc_gfx_bind_group rc_gfx_bind_group_make(const rc_gfx_bind_group_desc *desc)
{
    rc_gl_backend *b = &rc_gl_the_backend;

    RC_ASSERT(b->initialised);
    RC_ASSERT(desc);

    rc_gl_bind_group_layout layout = rc_genpool_gl_bind_group_layout_get(&b->layouts, desc->layout);
    uint32_t count = rc_gl_entry_count(layout.entries);
    rc_gl_bind_group group = {.pipeline = layout.pipeline, .group = layout.group, .binding_count = count};

    // An entry for each binding in the layout, and no more
    RC_ASSERT(rc_gl_bind_group_entry_count(desc) == count);
    for (uint32_t i = 0; i < count; i++) {
        group.bindings[i] = rc_gl_binding_of(layout.entries[i], rc_gl_entry_for(desc, layout.entries[i].binding));
    }

    return rc_genpool_gl_bind_group_add(&b->bind_groups, group, &b->arena);
}


void rc_gfx_bind_group_release(rc_gfx_bind_group group)
{
    rc_genpool_gl_bind_group_remove(&rc_gl_the_backend.bind_groups, group);
}
