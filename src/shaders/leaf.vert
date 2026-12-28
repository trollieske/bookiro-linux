#version 440
#extension GL_GOOGLE_include_directive : enable
layout(location = 0) in vec4 qt_Vertex;
layout(location = 1) in vec2 qt_MultiTexCoord0;
layout(location = 0) out vec2 uv;
layout(location = 1) out vec3 at;
layout(location = 2) out vec2 seen;
#include "leaf.glsl"

void main() {
    // The mesh's rows run down the page, one after the other from the spine out.
    // Whatever covers another part of the leaf is further out, so it comes last.
    float edge = extra.y * 3.0;
    uv = vec2(qt_MultiTexCoord0.y * (1.0 + edge), mix(-edge, page.y + edge, qt_MultiTexCoord0.x));
    at = leafPoint(uv);
    seen = vec2(at.x, page.y * 0.5 + (at.y - page.y * 0.5) * turn.z / (turn.z - at.z));
    gl_Position = qt_Matrix * vec4(page.w + seen.x * page.z * page.x, seen.y * page.x, 0.0, 1.0);
}
