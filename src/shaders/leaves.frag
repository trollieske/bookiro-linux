#version 440
#extension GL_GOOGLE_include_directive : require
#include "paper.glsl"

// The edges of the leaves under a page, where they stick out at the side and at
// the foot. Leaf s of the pile is the page itself grown by s * deep, corner and all.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float side;
    float dpr;
    float corner;
    vec2 size;
    vec2 origin;
    vec2 page;
    vec2 deep;
    vec4 paper;
};

float outside(vec2 p, vec2 box) {
    vec2 q = abs(p - box * vec2(0.0, 0.5)) - box * vec2(1.0, 0.5) + corner;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - corner;
}

void main() {
    // From the spine outwards, and from the head of the page down.
    vec2 at = qt_TexCoord0 * size + origin;
    if (side < 0.0) at.x = origin.x + size.x - qt_TexCoord0.x * size.x;
    float s = max((at.x - page.x) / deep.x, (at.y - page.y) / deep.y);
    for (int i = 0; i < 4; ++i)
        s += 0.8 * outside(at, page + max(s, 0.0) * deep) / max(deep.x, deep.y);
    float along = at.x - page.x > (at.y - page.y) * deep.x / deep.y ? at.y : at.x + 977.0;
    float thick = at.x > page.x ? deep.x : deep.y;
    float count = max(2.0, floor(deep.x * 0.62));
    // No two leaves were cut quite alike, and none lies quite straight.
    float u = s * count + 0.55 * (paperCloud(vec2(along * 0.006, s * count * 0.8)) - 0.5) + 0.22 * (paperCloud(vec2(along * 0.05, floor(s * count))) - 0.5);
    float leaf = floor(u), own = paperHash(vec2(leaf + 3.0, side + 7.0));
    float soft = count / (thick * dpr);
    float gap = 1.0 - smoothstep(0.30 + 0.22 * own - soft, 0.30 + 0.22 * own + soft, abs(fract(u) - 0.5) * 2.0);
    float bright = dot(paper.rgb, vec3(0.299, 0.587, 0.114));
    // Dark paper shows its edges by catching light, bright paper by shade between.
    vec3 lit = mix(paper.rgb + 0.19 + 0.09 * own, paper.rgb * paperShade(0.955 - 0.06 * own), smoothstep(0.2, 0.6, bright));
    vec3 dim = mix(paper.rgb + 0.02, paper.rgb * paperShade(0.66 - 0.10 * own), smoothstep(0.2, 0.6, bright));
    vec3 color = mix(lit, dim, gap * (0.75 + 0.25 * own)) * (1.0 - 0.14 * s);
    // The page on top keeps a little light from the first ones.
    color *= 1.0 - 0.30 * exp(-max(s, 0.0) * thick * 0.75);
    float ragged = 1.0 - (0.8 * paperCloud(vec2(along * 0.03, 5.0))) / thick;
    float cover = clamp((ragged - s) * thick * dpr + 0.5, 0.0, 1.0);
    fragColor = vec4(color, 1.0) * cover * qt_Opacity;
}
