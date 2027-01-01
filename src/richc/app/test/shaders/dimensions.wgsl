// dimensions.wgsl
//
// For the gfx tests of mips, arrays, cubes and 3D textures: a triangle covering the target, and a
// fragment entry point for each way of reading one. All but fs_shown give every pixel the same
// colour, what is at one place in the texture.

struct Varyings {
  @builtin(position) position : vec4f,
  @location(0) uv : vec2f,
}

// Where to read: coordinates, the layer last if there is one, and the mip. What is read is scaled.
struct Params {
  at : vec4f,
  scale : vec4f,
  level : f32,
}

@group(0) @binding(0) var<uniform> params : Params;
@group(0) @binding(1) var flat_texture : texture_2d<f32>;
@group(0) @binding(2) var array_texture : texture_2d_array<f32>;
@group(0) @binding(3) var cube_texture : texture_cube<f32>;
@group(0) @binding(4) var volume_texture : texture_3d<f32>;
@group(0) @binding(5) var uint_array_texture : texture_2d_array<u32>;
@group(0) @binding(6) var sint_volume_texture : texture_3d<i32>;
@group(0) @binding(7) var depth_array_texture : texture_depth_2d_array;
@group(0) @binding(8) var depth_cube_texture : texture_depth_cube;
@group(0) @binding(9) var other_texture : texture_2d<f32>;
@group(1) @binding(0) var filtering : sampler;
@group(1) @binding(1) var comparing : sampler_comparison;

@vertex
fn vs(@builtin(vertex_index) i : u32) -> Varyings {
  let uv = vec2f(f32(i & 1u) * 2.0, f32(i >> 1u) * 2.0);
  return Varyings(vec4f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0), uv);
}

// The texture over the whole target, in the mip the GPU picks
@fragment
fn fs_shown(in : Varyings) -> @location(0) vec4f {
  return params.scale * textureSample(flat_texture, filtering, in.uv);
}

@fragment
fn fs_flat() -> @location(0) vec4f {
  return textureSampleLevel(flat_texture, filtering, params.at.xy, params.level);
}

@fragment
fn fs_flat_load() -> @location(0) vec4f {
  return textureLoad(flat_texture, vec2u(params.at.xy), i32(params.level));
}

// The sum of two textures
@fragment
fn fs_flat_and_other() -> @location(0) vec4f {
  return textureLoad(flat_texture, vec2u(0u, 0u), 0) + textureLoad(other_texture, vec2u(0u, 0u), 0);
}

@fragment
fn fs_array() -> @location(0) vec4f {
  return textureSampleLevel(array_texture, filtering, params.at.xy, i32(params.at.z), params.level);
}

@fragment
fn fs_array_load() -> @location(0) vec4f {
  return params.scale * textureLoad(array_texture, vec2u(params.at.xy), i32(params.at.z), i32(params.level));
}

@fragment
fn fs_cube() -> @location(0) vec4f {
  return textureSampleLevel(cube_texture, filtering, params.at.xyz, params.level);
}

@fragment
fn fs_volume() -> @location(0) vec4f {
  return textureSampleLevel(volume_texture, filtering, params.at.xyz, params.level);
}

@fragment
fn fs_volume_load() -> @location(0) vec4f {
  return params.scale * textureLoad(volume_texture, vec3u(params.at.xyz), i32(params.level));
}

@fragment
fn fs_uint_array_load() -> @location(0) vec4f {
  return params.scale * vec4f(textureLoad(uint_array_texture, vec2u(params.at.xy), i32(params.at.z), i32(params.level)));
}

@fragment
fn fs_sint_volume_load() -> @location(0) vec4f {
  return params.scale * vec4f(textureLoad(sint_volume_texture, vec3u(params.at.xyz), i32(params.level)));
}

// White where 0.5 passes against the depth, black where it doesn't
@fragment
fn fs_depth_array() -> @location(0) vec4f {
  return vec4f(vec3f(textureSampleCompareLevel(depth_array_texture, comparing, params.at.xy, i32(params.at.z), 0.5)), 1.0);
}

@fragment
fn fs_depth_cube() -> @location(0) vec4f {
  return vec4f(vec3f(textureSampleCompareLevel(depth_cube_texture, comparing, params.at.xyz, 0.5)), 1.0);
}

// Sizes, in 255ths
@fragment
fn fs_array_size() -> @location(0) vec4f {
  return vec4f(vec3f(vec3u(textureDimensions(array_texture, i32(params.level)), textureNumLayers(array_texture))) / 255.0, 1.0);
}

@fragment
fn fs_volume_size() -> @location(0) vec4f {
  return vec4f(vec3f(textureDimensions(volume_texture, i32(params.level))) / 255.0, 1.0);
}
