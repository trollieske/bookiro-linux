#version 440
#extension GL_GOOGLE_include_directive : enable
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 fragColor;
#include "leaf.glsl"

// What the leaf takes from the pages beneath: the lamp's light, and near it some
// of the light from all around.
void main() {
    vec3 p = vec3(at, 0.0);
    float lamp = hidden(p, keyLight(), 0.30, 0.0);
    float room = hidden(p, vec3(0.0, 0.0, 1.0), 0.95, 0.0);
    float dark = paper.a;
    float shade = 1.0 - (1.0 - mix(0.17, 0.42, dark) * lamp) * (1.0 - mix(0.20, 0.40, dark) * room);
    shade += grain(gl_FragCoord.xy) * step(0.002, shade);
    fragColor = vec4(0.0, 0.0, 0.0, shade) * qt_Opacity;
}
