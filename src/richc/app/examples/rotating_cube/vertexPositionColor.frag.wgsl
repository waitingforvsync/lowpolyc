// From WebGPU's samples (https://github.com/webgpu/webgpu-samples), unchanged: see
// ../LICENSE.webgpu-samples.txt.

@fragment
fn main(
  @location(0) fragUV: vec2f,
  @location(1) fragPosition: vec4f
) -> @location(0) vec4f {
  return fragPosition;
}
