// solid.wgsl
//
// For the gfx tests: shapes from two vertex buffers, a position per vertex (z its depth) and an
// offset per instance, in one colour from a uniform buffer. The colour is in group 1, so the
// pipeline's 'auto' layout has an empty group 0, which a draw must still be given.

struct Solid {
  colour : vec4f,
}
@group(1) @binding(0) var<uniform> solid : Solid;

@vertex
fn vs(@location(0) position : vec3f, @location(1) offset : vec2f) -> @builtin(position) vec4f {
  return vec4f(position.xy + offset, position.z, 1.0);
}

@fragment
fn fs() -> @location(0) vec4f {
  return solid.colour;
}
