#version 440
#extension GL_GOOGLE_include_directive : require
#include "paper.glsl"

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float side;
    float dpr;
    float corner;
    vec2 size;
    vec4 paper;
};

void main() {
    vec2 at = qt_TexCoord0 * size;
    float bright = dot(paper.rgb, vec3(0.299, 0.587, 0.114));
    vec2 light = side == 0.0 ? vec2(1.0, 0.0) : paperLight(side > 0.0 ? at.x : size.x - at.x, size.x, bright);
    // The two corners away from the spine have been thumbed a little round.
    float out_ = side < 0.0 ? size.x - at.x : at.x;
    vec2 q = vec2(out_ - size.x, abs(at.y - size.y * 0.5) - size.y * 0.5) + corner;
    float cover = side == 0.0 ? 1.0 : clamp(0.5 - (length(max(q, 0.0)) - corner) * dpr, 0.0, 1.0);
    if (min(q.x, q.y) <= 0.0) cover = 1.0;
    fragColor = vec4(paper.rgb * paperShade(light.x) + light.y + paperTooth(floor(at * dpr)), 1.0) * cover * qt_Opacity;
}
