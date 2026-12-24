#version 450 core

struct VertexOut { vec4 pos; vec4 color; };
layout(std430, binding = 5) readonly buffer LineOutput { VertexOut verts[]; };

layout(location = 0) flat out vec4 vColor;
layout(location = 1) flat out float vLinearDepth;

void main() {
    VertexOut v = verts[gl_VertexIndex];
    gl_Position = v.pos;
    vColor = v.color;
    vLinearDepth = v.pos.w;  // view-space depth from perspective projection
}
