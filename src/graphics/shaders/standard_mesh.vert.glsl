#version 450 core

struct VertexOut { vec4 pos; vec4 color; };
layout(std430, binding = 3) readonly buffer MeshOutput { VertexOut verts[]; };

layout(location = 0) flat out vec4 vColor;

void main() {
    VertexOut v = verts[gl_VertexIndex];
    gl_Position = v.pos;
    vColor = v.color;
}
