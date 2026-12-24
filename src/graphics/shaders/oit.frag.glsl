#version 450 core

layout(location = 0) flat in vec4 vColor;
layout(location = 1) flat in float vLinearDepth;

layout(location = 0) out vec4 outAccum;
layout(location = 1) out vec4 outReveal;

float weight(float z) {
    // z is view-space depth (positive, = clip-space w from perspective projection)
    // Closer objects get higher weight -> rendered more prominently
    return clamp(10.0 / (1e-4 + pow(z / 0.01, 2.0) + pow(z / 200.0, 6.0)),
                 1e-2, 3e3);
}

void main() {
    float alpha = vColor.a;
    float w = weight(vLinearDepth) * alpha;

    // Accumulate weighted premultiplied color
    outAccum = vec4(vColor.rgb * alpha * w, alpha * w);

    // Revealage: product of (1 - alpha_i), blended multiplicatively
    outReveal = vec4(alpha, 0.0, 0.0, 0.0);
}
