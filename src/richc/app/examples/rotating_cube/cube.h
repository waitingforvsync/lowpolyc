// cube.h
//
// The cube from WebGPU's samples (meshes/cube.ts): 36 vertices, two triangles for each face, each
// a position, a colour and a texture coordinate. See ../LICENSE.webgpu-samples.txt.

#ifndef RC_EXAMPLE_CUBE_H_
#define RC_EXAMPLE_CUBE_H_

enum {
    CUBE_VERTEX_SIZE = 4 * 10,  // the byte size of one cube vertex
    CUBE_POSITION_OFFSET = 0,
    CUBE_COLOR_OFFSET = 4 * 4,  // the byte offset of the colour
    CUBE_UV_OFFSET = 4 * 8,
    CUBE_VERTEX_COUNT = 36
};

// clang-format off
static const float cube_vertex_array[] = {
    // float4 position, float4 color, float2 uv
     1.0f, -1.0f,  1.0f,  1.0f,    1.0f,  0.0f,  1.0f,  1.0f,    0.0f,  1.0f,
    -1.0f, -1.0f,  1.0f,  1.0f,    0.0f,  0.0f,  1.0f,  1.0f,    1.0f,  1.0f,
    -1.0f, -1.0f, -1.0f,  1.0f,    0.0f,  0.0f,  0.0f,  1.0f,    1.0f,  0.0f,
     1.0f, -1.0f, -1.0f,  1.0f,    1.0f,  0.0f,  0.0f,  1.0f,    0.0f,  0.0f,
     1.0f, -1.0f,  1.0f,  1.0f,    1.0f,  0.0f,  1.0f,  1.0f,    0.0f,  1.0f,
    -1.0f, -1.0f, -1.0f,  1.0f,    0.0f,  0.0f,  0.0f,  1.0f,    1.0f,  0.0f,

     1.0f,  1.0f,  1.0f,  1.0f,    1.0f,  1.0f,  1.0f,  1.0f,    0.0f,  1.0f,
     1.0f, -1.0f,  1.0f,  1.0f,    1.0f,  0.0f,  1.0f,  1.0f,    1.0f,  1.0f,
     1.0f, -1.0f, -1.0f,  1.0f,    1.0f,  0.0f,  0.0f,  1.0f,    1.0f,  0.0f,
     1.0f,  1.0f, -1.0f,  1.0f,    1.0f,  1.0f,  0.0f,  1.0f,    0.0f,  0.0f,
     1.0f,  1.0f,  1.0f,  1.0f,    1.0f,  1.0f,  1.0f,  1.0f,    0.0f,  1.0f,
     1.0f, -1.0f, -1.0f,  1.0f,    1.0f,  0.0f,  0.0f,  1.0f,    1.0f,  0.0f,

    -1.0f,  1.0f,  1.0f,  1.0f,    0.0f,  1.0f,  1.0f,  1.0f,    0.0f,  1.0f,
     1.0f,  1.0f,  1.0f,  1.0f,    1.0f,  1.0f,  1.0f,  1.0f,    1.0f,  1.0f,
     1.0f,  1.0f, -1.0f,  1.0f,    1.0f,  1.0f,  0.0f,  1.0f,    1.0f,  0.0f,
    -1.0f,  1.0f, -1.0f,  1.0f,    0.0f,  1.0f,  0.0f,  1.0f,    0.0f,  0.0f,
    -1.0f,  1.0f,  1.0f,  1.0f,    0.0f,  1.0f,  1.0f,  1.0f,    0.0f,  1.0f,
     1.0f,  1.0f, -1.0f,  1.0f,    1.0f,  1.0f,  0.0f,  1.0f,    1.0f,  0.0f,

    -1.0f, -1.0f,  1.0f,  1.0f,    0.0f,  0.0f,  1.0f,  1.0f,    0.0f,  1.0f,
    -1.0f,  1.0f,  1.0f,  1.0f,    0.0f,  1.0f,  1.0f,  1.0f,    1.0f,  1.0f,
    -1.0f,  1.0f, -1.0f,  1.0f,    0.0f,  1.0f,  0.0f,  1.0f,    1.0f,  0.0f,
    -1.0f, -1.0f, -1.0f,  1.0f,    0.0f,  0.0f,  0.0f,  1.0f,    0.0f,  0.0f,
    -1.0f, -1.0f,  1.0f,  1.0f,    0.0f,  0.0f,  1.0f,  1.0f,    0.0f,  1.0f,
    -1.0f,  1.0f, -1.0f,  1.0f,    0.0f,  1.0f,  0.0f,  1.0f,    1.0f,  0.0f,

     1.0f,  1.0f,  1.0f,  1.0f,    1.0f,  1.0f,  1.0f,  1.0f,    0.0f,  1.0f,
    -1.0f,  1.0f,  1.0f,  1.0f,    0.0f,  1.0f,  1.0f,  1.0f,    1.0f,  1.0f,
    -1.0f, -1.0f,  1.0f,  1.0f,    0.0f,  0.0f,  1.0f,  1.0f,    1.0f,  0.0f,
    -1.0f, -1.0f,  1.0f,  1.0f,    0.0f,  0.0f,  1.0f,  1.0f,    1.0f,  0.0f,
     1.0f, -1.0f,  1.0f,  1.0f,    1.0f,  0.0f,  1.0f,  1.0f,    0.0f,  0.0f,
     1.0f,  1.0f,  1.0f,  1.0f,    1.0f,  1.0f,  1.0f,  1.0f,    0.0f,  1.0f,

     1.0f, -1.0f, -1.0f,  1.0f,    1.0f,  0.0f,  0.0f,  1.0f,    0.0f,  1.0f,
    -1.0f, -1.0f, -1.0f,  1.0f,    0.0f,  0.0f,  0.0f,  1.0f,    1.0f,  1.0f,
    -1.0f,  1.0f, -1.0f,  1.0f,    0.0f,  1.0f,  0.0f,  1.0f,    1.0f,  0.0f,
     1.0f,  1.0f, -1.0f,  1.0f,    1.0f,  1.0f,  0.0f,  1.0f,    0.0f,  0.0f,
     1.0f, -1.0f, -1.0f,  1.0f,    1.0f,  0.0f,  0.0f,  1.0f,    0.0f,  1.0f,
    -1.0f,  1.0f, -1.0f,  1.0f,    0.0f,  1.0f,  0.0f,  1.0f,    1.0f,  0.0f,
};
// clang-format on

#endif // RC_EXAMPLE_CUBE_H_
