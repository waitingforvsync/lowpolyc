// text.wgsl
//
// Draws rc_text_quads (gfx/text.h), an instance each, from an atlas of signed distances.

struct Uniforms {
  pixels_to_clip : vec2f,  // y up, as clip space is
  spread : f32,            // how many texels a sample of 0 or 1 is from the outline
}

struct Varyings {
  @builtin(position) position : vec4f,
  @location(0) texel : vec2f,
  @location(1) @interpolate(flat, either) color : vec4f,
  @location(2) @interpolate(flat, either) thickening : f32,
}

@group(0) @binding(0) var<uniform> uniforms : Uniforms;
@group(0) @binding(1) var atlas : texture_2d<f32>;
@group(0) @binding(2) var atlas_sampler : sampler;

// Boxes are their least corner, then their greatest
@vertex
fn vs(
  @builtin(vertex_index) i : u32,
  @location(0) box : vec4f,
  @location(1) texels : vec4f,
  @location(2) color : vec4f,
  @location(3) thickening : f32,
) -> Varyings {
  let corner = vec2f(f32(i & 1u), f32(i >> 1u));
  let pixel = mix(box.xy, box.zw, corner);

  return Varyings(
    vec4f(pixel * uniforms.pixels_to_clip + vec2f(-1.0, 1.0), 0.0, 1.0),
    mix(texels.xy, texels.zw, corner),
    color,
    thickening,
  );
}

@fragment
fn fs(in : Varyings) -> @location(0) vec4f {
  let value = textureSample(atlas, atlas_sampler, in.texel / vec2f(textureDimensions(atlas))).r;
  let distance = (value * 2.0 - 1.0) * uniforms.spread;

  // How many texels a pixel is across. It comes from where the texels are, which changes evenly
  // over the quad, and not from the distance, whose changes jump about where edges meet.
  let dx = dpdx(in.texel);
  let dy = dpdy(in.texel);
  let texels_per_pixel = sqrt((dot(dx, dx) + dot(dy, dy)) * 0.5);

  // A pixel whose centre is on the outline is half covered, and one half a pixel inside it wholly.
  // Distances stop at the spread, so a pixel wider than both sides of it counts as just that wide,
  // or the whole quad would show faintly.
  let coverage = clamp(distance / min(texels_per_pixel, uniforms.spread * 2.0) + 0.5, 0.0, 1.0);

  // Wholly thickened, black text leaves (1 - coverage)^2.2 of the light of white behind it, which
  // sRGB holds as about 1 - coverage, and so looks as far from white as the pixel is covered
  let thickest = 1.0 - pow(1.0 - coverage, 2.2);
  let thickened = mix(coverage, thickest, in.thickening);

  // Premultiplied, as the pipeline blends it
  return vec4f(in.color.rgb, 1.0) * (in.color.a * thickened);
}
