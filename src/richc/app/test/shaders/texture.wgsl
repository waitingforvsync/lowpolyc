// texture.wgsl
//
// For the gfx texture tests: a triangle covering the target, with uv 0 to 1 from its top left to
// its bottom right, and a fragment entry point for each way of reading a texture.

struct Varyings {
  @builtin(position) position : vec4f,
  @location(0) uv : vec2f,
  @location(1) tint : vec4f,
}

// How values read become colours, and which part of the texture is shown
struct Params {
  scale : vec4f,
  bias : vec4f,
  uv_scale : vec2f,
  uv_bias : vec2f,
}

@group(0) @binding(0) var<uniform> params : Params;
@group(0) @binding(1) var float_texture : texture_2d<f32>;
@group(0) @binding(2) var uint_texture : texture_2d<u32>;
@group(0) @binding(3) var sint_texture : texture_2d<i32>;
@group(0) @binding(4) var depth_texture : texture_depth_2d;
@group(0) @binding(5) var second_texture : texture_2d<f32>;
@group(0) @binding(6) var<uniform> offset : vec4f;
@group(1) @binding(0) var first_sampler : sampler;
@group(1) @binding(1) var second_sampler : sampler;
@group(1) @binding(2) var depth_sampler : sampler_comparison;

fn covering(i : u32) -> Varyings {
  let uv = vec2f(f32(i & 1u) * 2.0, f32(i >> 1u) * 2.0);
  return Varyings(vec4f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0), uv, vec4f(1.0));
}

// The texel of a texture of size that uv is in
fn texel_at(uv : vec2f, size : vec2u) -> vec2u {
  return vec2u(uv * vec2f(size));
}

fn shown(value : vec4f) -> vec4f {
  return value * params.scale + params.bias;
}

@vertex
fn vs(@builtin(vertex_index) i : u32) -> Varyings {
  return covering(i);
}

// Tints what is drawn by the texture's first texel, so both stages can read one texture
@vertex
fn vs_tinted(@builtin(vertex_index) i : u32) -> Varyings {
  var out = covering(i);
  out.tint = textureLoad(float_texture, vec2u(0u, 0u), 0);
  return out;
}

@fragment
fn fs_sample(in : Varyings) -> @location(0) vec4f {
  return in.tint * shown(textureSample(float_texture, first_sampler, in.uv * params.uv_scale + params.uv_bias));
}

// One texture through two samplers, the second on the right
@fragment
fn fs_two_samplers(in : Varyings) -> @location(0) vec4f {
  let first = textureSample(float_texture, first_sampler, in.uv);
  let second = textureSample(float_texture, second_sampler, in.uv);
  return select(first, second, in.uv.x > 0.5);
}

// Two textures, the second on the right, and two uniform buffers, with bindings in between
@fragment
fn fs_two_textures(in : Varyings) -> @location(0) vec4f {
  let first = textureLoad(float_texture, vec2u(0u, 0u), 0);
  let second = textureLoad(second_texture, vec2u(0u, 0u), 0);
  return shown(select(first, second, in.uv.x > 0.5)) + offset;
}

@fragment
fn fs_ones() -> @location(0) vec4f {
  return vec4f(1.0);
}

@fragment
fn fs_uint() -> @location(0) vec4u {
  return vec4u(51u, 102u, 204u, 153u);
}

@fragment
fn fs_sint() -> @location(0) vec4i {
  return vec4i(-51, -77, -123, -102);
}

@fragment
fn fs_load(in : Varyings) -> @location(0) vec4f {
  return in.tint * shown(textureLoad(float_texture, texel_at(in.uv, textureDimensions(float_texture)), 0));
}

@fragment
fn fs_load_uint(in : Varyings) -> @location(0) vec4f {
  return shown(vec4f(textureLoad(uint_texture, texel_at(in.uv, textureDimensions(uint_texture)), 0)));
}

@fragment
fn fs_load_sint(in : Varyings) -> @location(0) vec4f {
  return shown(vec4f(textureLoad(sint_texture, texel_at(in.uv, textureDimensions(sint_texture)), 0)));
}

@fragment
fn fs_load_depth(in : Varyings) -> @location(0) vec4f {
  return shown(vec4f(textureLoad(depth_texture, texel_at(in.uv, textureDimensions(depth_texture)), 0)));
}

// White where 0.5 passes against the depth, black where it doesn't
@fragment
fn fs_compare(in : Varyings) -> @location(0) vec4f {
  return vec4f(vec3f(textureSampleCompare(depth_texture, depth_sampler, in.uv, 0.5)), 1.0);
}
