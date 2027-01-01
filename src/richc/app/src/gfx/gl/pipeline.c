// pipeline.c
//
// The OpenGL ES 3.0 backend's shader modules, render pipelines, their 'auto' layouts, and bind
// groups. backend.h says how the backend fits together.
//
// A pipeline's layout comes from the bindings its two entry points use. Binding points come from
// the layout, not the program: group g's uniform buffers take points from
// RC_GL_UNIFORM_BUFFERS_PER_GROUP * g on, in binding order. So a bind group knows its points
// without its pipeline, and set_bind_group is glBindBufferRange calls.
//
// Texture units are the pipeline's instead. GLSL combines a texture with a sampler in one unit, and
// which pairs there are is the shaders' business, so each pair they use has a unit, and draws bind
// its texture and sampler from the bind groups set.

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

// Print what GL says went wrong in step (compiling or linking) for what,
// as log_length bytes from get_log.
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


// Merge entry into existing, which a stage or slot before added for the same binding: they must
// agree on what it is. Its least size is the larger of theirs, and it is filtered if either is.
static void rc_gl_merge_entry(rc_gl_layout_entry *existing, rc_gl_layout_entry entry)
{
    RC_ASSERT(existing->type == entry.type && existing->sample_type == entry.sample_type && existing->dimension == entry.dimension);
    existing->min_size = rc_max_u32(existing->min_size, entry.min_size);
    existing->filtered = existing->filtered || entry.filtered;
}


// The rc_gfx_texture_view_dimension of a texture that a shader declares as dimension, an
// rc_shader_dimension, or NONE for what isn't a texture. GLSL ES has no 1D or cube array ones, so
// the translator has refused them.
static uint8_t rc_gl_view_dimension(uint8_t dimension)
{
    switch ((rc_shader_dimension)dimension) {
        case RC_SHADER_DIMENSION_NONE:
            return RC_GFX_TEXTURE_VIEW_DIMENSION_NONE;
        case RC_SHADER_DIMENSION_2D:
            return RC_GFX_TEXTURE_VIEW_DIMENSION_2D;
        case RC_SHADER_DIMENSION_2D_ARRAY:
            return RC_GFX_TEXTURE_VIEW_DIMENSION_2D_ARRAY;
        case RC_SHADER_DIMENSION_3D:
            return RC_GFX_TEXTURE_VIEW_DIMENSION_3D;
        case RC_SHADER_DIMENSION_CUBE:
            return RC_GFX_TEXTURE_VIEW_DIMENSION_CUBE;
        default:
            RC_UNREACHABLE();
    }
}


// Add binding to its group in layout, in binding order, or merge it if it is there already.
// filtered says whether it is a texture read with a sampler.
static void rc_gl_add_binding(rc_gl_layout *layout, rc_shader_binding binding, bool filtered)
{
    RC_ASSERT(binding.group < RC_GFX_MAX_BIND_GROUPS);

    rc_gl_layout_entry *entries = layout->groups[binding.group];
    uint32_t count = rc_gl_entry_count(entries);
    uint32_t at = 0;
    rc_gl_layout_entry entry = {
        .min_size = rc_gl_uniform_min_size(binding.min_size),
        .binding = binding.binding,
        .type = binding.type,
        .sample_type = binding.sample_type,
        .dimension = rc_gl_view_dimension(binding.dimension),
        .filtered = filtered
    };

    while (at < count && entries[at].binding < binding.binding) {
        at++;
    }

    if (at < count && entries[at].binding == binding.binding) {
        rc_gl_merge_entry(&entries[at], entry);
        return;
    }

    RC_ASSERT(count < RC_GFX_MAX_BIND_GROUP_ENTRIES);
    for (uint32_t i = count; i > at; i--) {
        entries[i] = entries[i - 1];
    }

    entries[at] = entry;
}


// The binding of stage's package that index names.
static rc_shader_binding rc_gl_stage_binding(rc_gl_stage stage, uint16_t index)
{
    return rc_view_shader_binding_get(stage.package->bindings, index);
}


// Add the texture slot of stage names to layout, and the sampler it is read with, if any.
static void rc_gl_add_texture(rc_gl_layout *layout, rc_gl_stage stage, rc_shader_slot slot)
{
    rc_shader_binding texture = rc_gl_stage_binding(stage, slot.binding);

    RC_ASSERT(!texture.multisampled);
    rc_gl_add_binding(layout, texture, slot.sampler != RC_SHADER_NONE);
    if (slot.sampler == RC_SHADER_NONE) {
        return;
    }

    rc_shader_binding sampler = rc_gl_stage_binding(stage, slot.sampler);

    // A plain sampler in an 'auto' layout is a filtering one, which can't read depth
    RC_ASSERT(sampler.type == RC_SHADER_BINDING_TYPE_COMPARISON_SAMPLER || texture.sample_type != RC_SHADER_SAMPLE_DEPTH);
    rc_gl_add_binding(layout, sampler, false);
}


// Add the bindings stage's program uses to layout: uniform buffers, textures and samplers.
static void rc_gl_add_stage_bindings(rc_gl_layout *layout, rc_gl_stage stage)
{
    uint32_t textures = 0;

    for (uint32_t i = 0; i < stage.program.slots.num; i++) {
        rc_shader_slot slot = rc_view_shader_slot_get(stage.program.slots, i);
        rc_shader_binding binding = rc_gl_stage_binding(stage, slot.binding);

        if (binding.type == RC_SHADER_BINDING_TYPE_TEXTURE) {
            rc_gl_add_texture(layout, stage, slot);
            textures++;
        }
        else {
            RC_ASSERT(binding.type == RC_SHADER_BINDING_TYPE_UNIFORM_BUFFER);
            rc_gl_add_binding(layout, binding, false);
        }
    }

    RC_ASSERT(textures <= RC_GL_MAX_STAGE_TEXTURE_UNITS);
}


// Give each uniform buffer in layout its GL binding point: group g's in binding order from
// RC_GL_UNIFORM_BUFFERS_PER_GROUP * g.
static void rc_gl_assign_points(rc_gl_layout *layout)
{
    for (uint32_t g = 0; g < RC_GFX_MAX_BIND_GROUPS; g++) {
        uint32_t count = rc_gl_entry_count(layout->groups[g]);
        uint32_t buffers = 0;

        for (uint32_t i = 0; i < count; i++) {
            if (layout->groups[g][i].type == RC_SHADER_BINDING_TYPE_UNIFORM_BUFFER) {
                layout->groups[g][i].point = (uint8_t)(RC_GL_UNIFORM_BUFFERS_PER_GROUP * g + buffers);
                buffers++;
            }
        }

        RC_ASSERT(buffers <= RC_GL_UNIFORM_BUFFERS_PER_GROUP);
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


// Where binding is in layout.
static rc_gl_binding_index rc_gl_index_of(const rc_gl_layout *layout, rc_shader_binding binding)
{
    const rc_gl_layout_entry *entries = layout->groups[binding.group];
    uint32_t count = rc_gl_entry_count(entries);

    for (uint32_t i = 0; i < count; i++) {
        if (entries[i].binding == binding.binding) {
            return (rc_gl_binding_index) {.group = binding.group, .index = (uint8_t)i};
        }
    }

    RC_UNREACHABLE();
}


// Point the uniform block called name in program at the binding point of the entry at. A block the
// linker found unused has no index, and needs no point.
static void rc_gl_bind_block(GLuint program, const char *name, const rc_gl_layout *layout, rc_gl_binding_index at)
{
    GLuint block = rc_glGetUniformBlockIndex(program, name);

    if (block != GL_INVALID_INDEX) {
        rc_glUniformBlockBinding(program, block, layout->groups[at.group][at.index].point);
    }
}


// True if a and b are the same.
static bool rc_gl_is_same_index(rc_gl_binding_index a, rc_gl_binding_index b)
{
    return a.group == b.group && a.index == b.index;
}


// True if a and b need the same texture and sampler.
static bool rc_gl_is_same_unit(rc_gl_texture_unit a, rc_gl_texture_unit b)
{
    if (a.sampled != b.sampled || !rc_gl_is_same_index(a.texture, b.texture)) {
        return false;
    }

    return !a.sampled || rc_gl_is_same_index(a.sampler, b.sampler);
}


// Which of units is unit, or their count if none is.
static uint32_t rc_gl_find_unit(const rc_gl_texture_units *units, rc_gl_texture_unit unit)
{
    uint32_t i = 0;

    while (i < units->count && !rc_gl_is_same_unit(units->units[i], unit)) {
        i++;
    }

    return i;
}


// What a texture unit needs for the texture slot of stage names.
static rc_gl_texture_unit rc_gl_unit_of(rc_gl_stage stage, rc_shader_slot slot, const rc_gl_layout *layout)
{
    bool sampled = slot.sampler != RC_SHADER_NONE;

    return (rc_gl_texture_unit) {
        .texture = rc_gl_index_of(layout, rc_gl_stage_binding(stage, slot.binding)),
        .sampler = sampled ? rc_gl_index_of(layout, rc_gl_stage_binding(stage, slot.sampler)) : (rc_gl_binding_index) {0},
        .sampled = sampled
    };
}


// Add to units what each texture slot of stage needs, unless the other stage already has.
static void rc_gl_add_stage_units(rc_gl_texture_units *units, rc_gl_stage stage, const rc_gl_layout *layout)
{
    for (uint32_t i = 0; i < stage.program.slots.num; i++) {
        rc_shader_slot slot = rc_view_shader_slot_get(stage.program.slots, i);

        if (rc_gl_stage_binding(stage, slot.binding).type != RC_SHADER_BINDING_TYPE_TEXTURE) {
            continue;
        }

        rc_gl_texture_unit unit = rc_gl_unit_of(stage, slot, layout);

        if (rc_gl_find_unit(units, unit) == units->count) {
            RC_ASSERT(units->count < RC_GL_MAX_TEXTURE_UNITS);
            units->units[units->count] = unit;
            units->count++;
        }
    }
}


// The texture units a pipeline of vertex and fragment needs, one for each pair of a texture and a
// sampler (or none) that either reads.
static rc_gl_texture_units rc_gl_units_of(rc_gl_stage vertex, rc_gl_stage fragment, const rc_gl_layout *layout)
{
    rc_gl_texture_units units = {0};

    rc_gl_add_stage_units(&units, vertex, layout);
    rc_gl_add_stage_units(&units, fragment, layout);
    return units;
}


// Point each uniform block that stage's code declares in program, which is in use, at its binding
// point in layout, and each combined sampler at its texture unit in units. The linker leaves out a
// sampler nothing uses, whose location GL then ignores.
static void rc_gl_bind_slots(GLuint program, rc_gl_stage stage, const rc_gl_layout *layout, const rc_gl_texture_units *units)
{
    for (uint32_t i = 0; i < stage.program.slots.num; i++) {
        rc_shader_slot slot = rc_view_shader_slot_get(stage.program.slots, i);
        rc_shader_binding binding = rc_gl_stage_binding(stage, slot.binding);
        char buffer[64] = {0};

        RC_ASSERT(slot.name.len < sizeof(buffer));

        const char *name = rc_str_as_cstr(slot.name, buffer, sizeof(buffer));

        if (binding.type == RC_SHADER_BINDING_TYPE_TEXTURE) {
            uint32_t unit = rc_gl_find_unit(units, rc_gl_unit_of(stage, slot, layout));

            rc_glUniform1i(rc_glGetUniformLocation(program, name), (GLint)unit);
        }
        else {
            rc_gl_bind_block(program, name, layout, rc_gl_index_of(layout, binding));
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


GLenum rc_gl_compare_func(uint8_t compare)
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


// True if output, an rc_shader_format, is of what sample_type, an rc_shader_sample, is of (floats,
// say), with channels components at least.
static bool rc_gl_output_fits(uint8_t output, uint8_t sample_type, uint32_t channels)
{
    switch ((rc_shader_sample)sample_type) {
        case RC_SHADER_SAMPLE_FLOAT:
            return output >= RC_SHADER_FORMAT_FLOAT32 + channels - 1 && output <= RC_SHADER_FORMAT_FLOAT32X4;
        case RC_SHADER_SAMPLE_SINT:
            return output >= RC_SHADER_FORMAT_SINT32 + channels - 1 && output <= RC_SHADER_FORMAT_SINT32X4;
        case RC_SHADER_SAMPLE_UINT:
            return output >= RC_SHADER_FORMAT_UINT32 + channels - 1 && output <= RC_SHADER_FORMAT_UINT32X4;
        default:
            return false;
    }
}


// The rc_shader_format of the colour fragment writes at location, or NONE if it writes none.
static uint8_t rc_gl_output_at(rc_shader_entry_point fragment, uint32_t location)
{
    for (uint32_t i = 0; i < fragment.outputs.num; i++) {
        rc_shader_location output = rc_view_shader_location_get(fragment.outputs, i);

        if (output.location == location) {
            return output.format;
        }
    }

    return RC_SHADER_FORMAT_NONE;
}


// ---- blending ----

// The channels an rc_gfx_color_target_state's write_mask has drawing write: rc_gfx_color_write
// bits, 0 for none.
static uint32_t rc_gl_written_channels(uint32_t write_mask)
{
    RC_ASSERT(write_mask <= RC_GFX_COLOR_WRITE_NOTHING);
    if (write_mask == 0) {
        return RC_GFX_COLOR_WRITE_ALL;
    }

    return write_mask == RC_GFX_COLOR_WRITE_NOTHING ? 0 : write_mask;
}


// True if nothing in component is given, which in both of a blend state's is no blending.
static bool rc_gl_is_blend_component_empty(rc_gfx_blend_component component)
{
    return component.operation == 0 && component.src_factor == 0 && component.dst_factor == 0;
}


// GL's equation for an rc_gfx_blend_operation.
static GLenum rc_gl_blend_equation(uint8_t operation)
{
    switch ((rc_gfx_blend_operation)operation) {
        case RC_GFX_BLEND_OPERATION_NONE:
        case RC_GFX_BLEND_OPERATION_ADD:
            return GL_FUNC_ADD;
        case RC_GFX_BLEND_OPERATION_SUBTRACT:
            return GL_FUNC_SUBTRACT;
        case RC_GFX_BLEND_OPERATION_REVERSE_SUBTRACT:
            return GL_FUNC_REVERSE_SUBTRACT;
        case RC_GFX_BLEND_OPERATION_MIN:
            return GL_MIN;
        case RC_GFX_BLEND_OPERATION_MAX:
            return GL_MAX;
        default:
            RC_UNREACHABLE();
    }
}


// GL's factor for an rc_gfx_blend_factor, NONE being none. GL's COLOR factors are, for alpha, the
// alpha of that colour, as WebGPU's are.
static GLenum rc_gl_blend_factor(uint8_t factor, GLenum none)
{
    switch ((rc_gfx_blend_factor)factor) {
        case RC_GFX_BLEND_FACTOR_NONE:
            return none;
        case RC_GFX_BLEND_FACTOR_ZERO:
            return GL_ZERO;
        case RC_GFX_BLEND_FACTOR_ONE:
            return GL_ONE;
        case RC_GFX_BLEND_FACTOR_SRC:
            return GL_SRC_COLOR;
        case RC_GFX_BLEND_FACTOR_ONE_MINUS_SRC:
            return GL_ONE_MINUS_SRC_COLOR;
        case RC_GFX_BLEND_FACTOR_SRC_ALPHA:
            return GL_SRC_ALPHA;
        case RC_GFX_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA:
            return GL_ONE_MINUS_SRC_ALPHA;
        case RC_GFX_BLEND_FACTOR_DST:
            return GL_DST_COLOR;
        case RC_GFX_BLEND_FACTOR_ONE_MINUS_DST:
            return GL_ONE_MINUS_DST_COLOR;
        case RC_GFX_BLEND_FACTOR_DST_ALPHA:
            return GL_DST_ALPHA;
        case RC_GFX_BLEND_FACTOR_ONE_MINUS_DST_ALPHA:
            return GL_ONE_MINUS_DST_ALPHA;
        case RC_GFX_BLEND_FACTOR_SRC_ALPHA_SATURATED:
            return GL_SRC_ALPHA_SATURATE;
        case RC_GFX_BLEND_FACTOR_CONSTANT:
            return GL_CONSTANT_COLOR;
        case RC_GFX_BLEND_FACTOR_ONE_MINUS_CONSTANT:
            return GL_ONE_MINUS_CONSTANT_COLOR;
        default:
            RC_UNREACHABLE();
    }
}


// How target is written to, in GL's terms.
static rc_gl_color_writes rc_gl_color_writes_of(const rc_gfx_color_target_state *target)
{
    rc_gfx_blend_component color = target->blend.color;
    rc_gfx_blend_component alpha = target->blend.alpha;
    uint32_t mask = rc_gl_written_channels(target->write_mask);

    if (rc_gl_is_blend_component_empty(color) && rc_gl_is_blend_component_empty(alpha)) {
        return (rc_gl_color_writes) {.mask = mask};
    }

    return (rc_gl_color_writes) {
        .mask = mask,
        .color_equation = rc_gl_blend_equation(color.operation),
        .color_src = rc_gl_blend_factor(color.src_factor, GL_ONE),
        .color_dst = rc_gl_blend_factor(color.dst_factor, GL_ZERO),
        .alpha_equation = rc_gl_blend_equation(alpha.operation),
        .alpha_src = rc_gl_blend_factor(alpha.src_factor, GL_ONE),
        .alpha_dst = rc_gl_blend_factor(alpha.dst_factor, GL_ZERO)
    };
}


// Check that component is given, as both of a blend state's must be, and that its factors are ONE
// if its operation uses none.
static void rc_gl_check_blend_component(rc_gfx_blend_component component)
{
    bool src_is_one = component.src_factor == RC_GFX_BLEND_FACTOR_NONE || component.src_factor == RC_GFX_BLEND_FACTOR_ONE;
    bool factorless = component.operation == RC_GFX_BLEND_OPERATION_MIN || component.operation == RC_GFX_BLEND_OPERATION_MAX;

    RC_ASSERT(!rc_gl_is_blend_component_empty(component));
    RC_ASSERT(!factorless || (src_is_one && component.dst_factor == RC_GFX_BLEND_FACTOR_ONE));
}


// True if an rc_gfx_blend_factor is the shader's alpha, or made from it.
static bool rc_gl_uses_src_alpha(uint8_t factor)
{
    bool is_alpha = factor == RC_GFX_BLEND_FACTOR_SRC_ALPHA || factor == RC_GFX_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;

    return is_alpha || factor == RC_GFX_BLEND_FACTOR_SRC_ALPHA_SATURATED;
}


// Check that target, which is blended, can be as it asks, with an output of the rc_shader_format
// output, or none.
static void rc_gl_check_blending(const rc_gfx_color_target_state *target, uint8_t output)
{
    bool uses_alpha = rc_gl_uses_src_alpha(target->blend.color.src_factor) || rc_gl_uses_src_alpha(target->blend.color.dst_factor);

    RC_ASSERT(rc_gl_format_of(target->format).blendable);
    rc_gl_check_blend_component(target->blend.color);
    rc_gl_check_blend_component(target->blend.alpha);
    RC_ASSERT(!uses_alpha || output == RC_SHADER_FORMAT_NONE || output == RC_SHADER_FORMAT_FLOAT32X4);
}


// Check that fragment can draw to target, its colour target i, as WebGPU does. It must write a
// colour there, unless none of it would be kept.
static void rc_gl_check_target(const rc_gfx_color_target_state *target, rc_shader_entry_point fragment, uint32_t i)
{
    rc_gl_format f = rc_gl_format_of(target->format);
    rc_gl_color_writes writes = rc_gl_color_writes_of(target);
    uint8_t output = rc_gl_output_at(fragment, i);

    rc_gl_check_drawable(target->format, RC_STR("rc_gfx_render_pipeline_make"));
    RC_ASSERT(output == RC_SHADER_FORMAT_NONE ? writes.mask == 0 : rc_gl_output_fits(output, f.sample_type, f.channels));
    if (writes.color_equation) {
        rc_gl_check_blending(target, output);
    }
}


// The formats of desc's colour targets, checking that the list has no gaps, and that fragment can
// draw to each.
static rc_gl_formats rc_gl_target_formats(const rc_gfx_fragment_state *desc, rc_shader_entry_point fragment)
{
    rc_gl_formats targets = {0};
    bool ended = false;

    for (uint32_t i = 0; i < RC_GFX_MAX_COLOR_ATTACHMENTS; i++) {
        const rc_gfx_color_target_state *target = &desc->targets[i];

        ended = ended || target->format == RC_GFX_TEXTURE_FORMAT_NONE;
        if (ended) {
            RC_ASSERT(target->format == RC_GFX_TEXTURE_FORMAT_NONE);
            continue;
        }

        rc_gl_check_target(target, fragment, i);
        targets.formats[i] = target->format;
    }

    return targets;
}


// How desc's colour targets are written to, which must be the same for all of them.
static rc_gl_color_writes rc_gl_common_color_writes(const rc_gfx_fragment_state *desc)
{
    rc_gl_color_writes writes = rc_gl_color_writes_of(&desc->targets[0]);

    for (uint32_t i = 1; i < RC_GFX_MAX_COLOR_ATTACHMENTS && desc->targets[i].format != RC_GFX_TEXTURE_FORMAT_NONE; i++) {
        rc_gl_color_writes others = rc_gl_color_writes_of(&desc->targets[i]);

        RC_ASSERT(rc_memcmp(&writes, &others, sizeof(writes)) == 0);
    }

    return writes;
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
    rc_gl_vertex_layouts layouts = {0};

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


// The GL program for vertex and fragment, with its uniform blocks pointed at layout's points, and
// its combined samplers at units.
static GLuint rc_gl_make_program(rc_gl_stage vertex, rc_gl_stage fragment, const rc_gl_layout *layout, const rc_gl_texture_units *units)
{
    GLuint program = rc_gl_program_make(rc_gl_stage_code(vertex), rc_gl_stage_code(fragment), RC_STR("rc_gfx_render_pipeline_make"));

    rc_glUseProgram(program);
    rc_gl_bind_slots(program, vertex, layout, units);
    rc_gl_bind_slots(program, fragment, layout, units);
    return program;
}


// Check desc's depth test, which needs a depth format and a compare function, or neither.
static void rc_gl_check_depth_stencil(const rc_gfx_depth_stencil_state *desc)
{
    if (desc->format == RC_GFX_TEXTURE_FORMAT_NONE) {
        RC_ASSERT(desc->depth_compare == RC_GFX_COMPARE_FUNCTION_NONE && !desc->depth_write_enabled);
        return;
    }

    RC_ASSERT(rc_gl_is_depth_format(desc->format));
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
    rc_gl_texture_units units = rc_gl_units_of(vertex, fragment, &layout);
    bool depth = desc->depth_stencil.format != RC_GFX_TEXTURE_FORMAT_NONE;

    rc_gl_check_vertex_input(&desc->vertex, vertex.entry);
    rc_gl_check_depth_stencil(&desc->depth_stencil);

    rc_gl_pipeline p = {
        .program = rc_gl_make_program(vertex, fragment, &layout, &units),
        .vertex_array = rc_gl_make_vertex_array(desc->vertex.buffers),
        .mode = rc_gl_mode(desc->primitive.topology),
        .front_face = rc_gl_front_face(desc->primitive.front_face),
        .cull_face = rc_gl_cull_face(desc->primitive.cull_mode),
        .depth_func = depth ? rc_gl_compare_func(desc->depth_stencil.depth_compare) : 0,
        .depth_write = desc->depth_stencil.depth_write_enabled ? GL_TRUE : GL_FALSE,
        .color_writes = rc_gl_common_color_writes(&desc->fragment),
        .targets = rc_gl_target_formats(&desc->fragment, fragment.entry),
        .depth_format = desc->depth_stencil.format,
        .vertex = rc_gl_vertex_layouts_of(&desc->vertex),
        .textures = units,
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

// How many of its three resources r has set: none at the end of an entry list, and otherwise one.
static uint32_t rc_gl_resource_count(const rc_gfx_binding_resource *r)
{
    uint32_t sampler = rc_gfx_sampler_is_none(r->sampler) ? 0 : 1;
    uint32_t texture = rc_gfx_texture_is_none(r->texture_view.texture) ? 0 : 1;
    uint32_t buffer = rc_gfx_buffer_is_none(r->buffer) ? 0 : 1;

    return sampler + texture + buffer;
}


// How many entries desc has: those before the first with no resource, after which none may have
// one. Each has only one.
static uint32_t rc_gl_bind_group_entry_count(const rc_gfx_bind_group_desc *desc)
{
    uint32_t count = 0;

    for (uint32_t i = 0; i < RC_GFX_MAX_BIND_GROUP_ENTRIES; i++) {
        uint32_t resources = rc_gl_resource_count(&desc->entries[i].resource);

        RC_ASSERT(resources == 0 || (resources == 1 && count == i));
        count += resources;
    }

    return count;
}


// The index of the entry that binds binding among desc's first count, which there must be one of.
static uint32_t rc_gl_entry_for(const rc_gfx_bind_group_desc *desc, uint32_t count, uint32_t binding)
{
    uint32_t found = RC_INDEX_NONE;

    for (uint32_t i = 0; i < count; i++) {
        if (desc->entries[i].binding == binding) {
            RC_ASSERT(found == RC_INDEX_NONE);
            found = i;
        }
    }

    RC_ASSERT(found != RC_INDEX_NONE);
    return found;
}


// What a bind group binds for layout's entry, from r: a range of a uniform buffer, at a multiple of
// 256, no smaller than the binding needs and no larger than GL ES allows.
static rc_gl_binding rc_gl_buffer_binding(rc_gl_layout_entry layout, const rc_gfx_binding_resource *r)
{
    rc_gl_buffer buffer = rc_genpool_gl_buffer_get(&rc_gl_the_backend.buffers, r->buffer);

    RC_ASSERT(buffer.usage & RC_GFX_BUFFER_USAGE_UNIFORM);
    RC_ASSERT(r->offset % RC_GL_UNIFORM_OFFSET_ALIGNMENT == 0 && r->offset <= buffer.size);

    uint32_t size = r->size ? r->size : buffer.size - r->offset;

    RC_ASSERT(size <= buffer.size - r->offset);
    RC_ASSERT(size >= layout.min_size && size <= RC_GL_MAX_UNIFORM_BINDING_SIZE);
    return (rc_gl_binding) {
        .type = layout.type,
        .point = layout.point,
        .range = {.buffer = r->buffer, .offset = r->offset, .size = size}
    };
}


// True if a shader that reads a texture as layout's entry says can read format, an
// rc_gfx_texture_format. One that reads floats without a sampler can read any float format, and any
// depth one.
static bool rc_gl_can_read(rc_gl_layout_entry layout, uint8_t format)
{
    rc_gl_format f = rc_gl_format_of(format);

    if (layout.sample_type != RC_SHADER_SAMPLE_FLOAT) {
        return f.sample_type == layout.sample_type;
    }

    if (layout.filtered) {
        return f.filterable;
    }

    return f.sample_type == RC_SHADER_SAMPLE_FLOAT || f.sample_type == RC_SHADER_SAMPLE_DEPTH;
}


// What a bind group binds for layout's entry, from r: a view of a texture made to be bound, showing
// all its layers, in the dimension it was made to be bound with, which is the shader's, and of a
// format the shader can read as it does.
static rc_gl_binding rc_gl_texture_binding(rc_gl_layout_entry layout, const rc_gfx_binding_resource *r)
{
    rc_gfx_texture_view view = r->texture_view;
    rc_gl_texture t = rc_genpool_gl_texture_get(&rc_gl_the_backend.textures, view.texture);

    RC_ASSERT(t.usage & RC_GFX_TEXTURE_USAGE_TEXTURE_BINDING);
    RC_ASSERT(view.dimension == layout.dimension && view.dimension == t.binding_dimension);
    RC_ASSERT(view.array_layer_count == rc_gl_layer_count(&t) && rc_gl_is_view_format_of(view.format, &t));
    RC_ASSERT(rc_gl_can_read(layout, view.format));
    return (rc_gl_binding) {.type = layout.type, .view = view};
}


// What a bind group binds for layout's entry, from r: a sampler that compares, or doesn't, as the
// shader expects.
static rc_gl_binding rc_gl_sampler_binding(rc_gl_layout_entry layout, const rc_gfx_binding_resource *r)
{
    rc_gl_sampler sampler = rc_genpool_gl_sampler_get(&rc_gl_the_backend.samplers, r->sampler);

    RC_ASSERT(sampler.comparison == (layout.type == RC_SHADER_BINDING_TYPE_COMPARISON_SAMPLER));
    return (rc_gl_binding) {.type = layout.type, .sampler = r->sampler};
}


// What a bind group binds for layout's entry, from r, whose one resource must be of its type: the
// others' handles are none, which their pools catch.
static rc_gl_binding rc_gl_binding_of(rc_gl_layout_entry layout, const rc_gfx_binding_resource *r)
{
    switch ((rc_shader_binding_type)layout.type) {
        case RC_SHADER_BINDING_TYPE_UNIFORM_BUFFER:
            return rc_gl_buffer_binding(layout, r);
        case RC_SHADER_BINDING_TYPE_TEXTURE:
            return rc_gl_texture_binding(layout, r);
        case RC_SHADER_BINDING_TYPE_SAMPLER:
        case RC_SHADER_BINDING_TYPE_COMPARISON_SAMPLER:
            return rc_gl_sampler_binding(layout, r);
        default:
            RC_UNREACHABLE();
    }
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
        uint32_t entry = rc_gl_entry_for(desc, count, layout.entries[i].binding);

        group.bindings[i] = rc_gl_binding_of(layout.entries[i], &desc->entries[entry].resource);
    }

    return rc_genpool_gl_bind_group_add(&b->bind_groups, group, &b->arena);
}


void rc_gfx_bind_group_release(rc_gfx_bind_group group)
{
    rc_genpool_gl_bind_group_remove(&rc_gl_the_backend.bind_groups, group);
}
