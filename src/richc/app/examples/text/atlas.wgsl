// atlas.wgsl
//
// Shows a font's atlas as it is, a texel to a pixel: how far each is from an outline, in grey.

struct Uniforms {
  corner : vec2f,       // where the atlas's top left goes, in pixels
  target_size : vec2f,
}

@group(0) @binding(0) var<uniform> uniforms : Uniforms;
@group(0) @binding(1) var atlas : texture_2d<f32>;

@vertex
fn vs(@builtin(vertex_index) i : u32) -> @builtin(position) vec4f {
  let unit = vec2f(f32(i & 1u), f32(i >> 1u));
  let pixel = uniforms.corner + unit * vec2f(textureDimensions(atlas));
  let clip = pixel / uniforms.target_size * 2.0 - 1.0;

  return vec4f(clip.x, -clip.y, 0.0, 1.0);
}

@fragment
fn fs(@builtin(position) position : vec4f) -> @location(0) vec4f {
  let value = textureLoad(atlas, vec2u(position.xy - uniforms.corner), 0).r;

  // The target takes linear colours, so decode the value, to look as it would in an image
  return vec4f(vec3f(pow(value, 2.2)), 1.0);
}
