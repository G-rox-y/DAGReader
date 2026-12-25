#version 450 core

layout(input_attachment_index = 0, binding = 0) uniform subpassInputMS accumAtt;
layout(input_attachment_index = 1, binding = 1) uniform subpassInputMS revealAtt;

layout(location = 0) out vec4 outColor;

void main() {
    vec4  accum  = subpassLoad(accumAtt, 0);
    float reveal = subpassLoad(revealAtt, 0).r;

    // No transparent geometry at this pixel -> discard, keep background
    if (accum.a < 1e-5) discard;

    vec3 avgColor = accum.rgb / accum.a;  // weighted average

    // Composite: avgColor over background
    // Output premultiplied with (1 - revealage), blend with ONE / ONE_MINUS_SRC_ALPHA
    // gives: avgColor*(1-reveal) + background*reveal
    outColor = vec4(avgColor * (1.0 - reveal), 1.0 - reveal);
}
