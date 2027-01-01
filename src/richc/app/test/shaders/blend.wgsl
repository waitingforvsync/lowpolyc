// blend.wgsl
//
// For the gfx blending tests: a triangle covering the target, in one colour, from a uniform buffer.

@group(0) @binding(0) var<uniform> colour : vec4f;

@vertex
fn vs(@builtin(vertex_index) i : u32) -> @builtin(position) vec4f {
  return vec4f(f32(i & 1u) * 4.0 - 1.0, f32(i >> 1u) * 4.0 - 1.0, 0.0, 1.0);
}

@fragment
fn fs() -> @location(0) vec4f {
  return colour;
}

// Writes no colour, for a target whose write mask is nothing
@fragment
fn fs_nothing() {
}
