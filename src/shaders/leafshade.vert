#version 440
#extension GL_GOOGLE_include_directive : enable
layout(location = 0) in vec4 qt_Vertex;
layout(location = 1) in vec2 qt_MultiTexCoord0;
layout(location = 0) out vec2 at;
#include "leaf.glsl"

void main() {
    float x = (qt_Vertex.x - extra.z - page.w) / page.x * page.z;
    at = vec2(clamp(x, span.x, span.y), max(qt_Vertex.y / page.x, turn.w));
    gl_Position = qt_Matrix * vec4(page.w + extra.z + at.x * page.z * page.x, at.y * page.x, qt_Vertex.zw);
}
