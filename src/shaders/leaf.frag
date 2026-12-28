#version 440
#extension GL_GOOGLE_include_directive : enable
layout(location = 0) in vec2 uv;
layout(location = 1) in vec3 at;
layout(location = 2) in vec2 seen;
layout(location = 0) out vec4 fragColor;
#include "leaf.glsl"
layout(binding = 1) uniform sampler2D rising;
layout(binding = 2) uniform sampler2D landing;

vec3 print(sampler2D side, vec4 page, vec2 p) {
    vec4 ink = texture(side, page.xy + p * page.zw);
    return ink.rgb + paper.rgb * (1.0 - ink.a);
}

// Where the leaf turns away, many of the texture's pixels share one on the screen.
vec3 print(sampler2D side, vec4 page, vec2 p, vec2 wide, float many) {
    if (many < 1.4) return print(side, page, p);
    vec3 sum = vec3(0.0);
    for (int i = 0; i < 6; ++i) sum += print(side, page, p + wide * ((float(i) + 0.5) / 6.0 - 0.5));
    return sum / 6.0;
}

void main() {
    // Which side this is, from how the leaf's own axes lie on the screen. It is
    // the same whichever way up the graphics API draws.
    vec2 ux = vec2(dFdx(uv.x), dFdy(uv.x)), uy = vec2(dFdx(uv.y), dFdy(uv.y));
    vec2 sx = vec2(dFdx(seen.x), dFdy(seen.x)), sy = vec2(dFdx(seen.y), dFdy(seen.y));
    bool first = (ux.x * uy.y - ux.y * uy.x) * (sx.x * sy.y - sx.y * sy.x) > 0.0;
    vec2 leaf = vec2(uv.x, uv.y / page.y), turned = vec2(1.0 - leaf.x, leaf.y);
    bool right = page.z > 0.0;
    vec2 a = right ? leaf : turned, b = right ? turned : leaf;
    bool blank = first ? extra.x < -0.5 : extra.x > 0.5;
    // Across the screen, which is how the leaf narrows. In a mirrored side, too.
    vec2 wide = vec2(ux.x, uy.x / page.y);
    float many = length(ux) * 0.5 / extra.y;
    if (first != right) wide.x = -wide.x;
    vec3 color = blank ? paper.rgb : first ? print(rising, rose, a, wide, many) : print(landing, lands, b, wide, many);

    vec3 n = normalize(leafNormal(uv));
    vec3 eye = normalize(vec3(0.0, page.y * 0.5 - at.y, turn.z - at.z));
    if (!first) n = -n;
    float facing = dot(n, eye);
    vec3 key = keyLight();
    float lit = dot(n, normalize(key)) * length(key);
    float dark = paper.a, lift = smoothstep(0.0, 0.25, at.z);

    // The other side's print, faint, where light comes through the raised leaf.
    float through = 0.055 * lift + 0.10 * clamp(-lit, 0.0, 1.0) * lift;
    if (through > 0.002) {
        vec2 c = first ? b : a, px = vec2(1.6, 1.6) * extra.y * 2.0;
        px.y /= page.y;
        bool none = first ? extra.x > 0.5 : extra.x < -0.5;
        vec3 other = none ? paper.rgb : first
            ? 0.5 * (print(landing, lands, c + px) + print(landing, lands, c - px))
            : 0.5 * (print(rising, rose, c + px) + print(rising, rose, c - px));
        color += (other - paper.rgb) * through;
    }

    // Lying flat gives exactly 1, on either side.
    float shade = 1.0 + 0.30 * (max(lit, 0.0) + 0.45 * max(-lit, 0.0) - 1.0) + 0.16 * (n.z - 1.0);
    float self = span.z > 0.5 ? hidden(at + n * 0.004, key, 0.35, 0.03) : 0.0;
    shade *= 1.0 - mix(0.20, 0.42, dark) * self;
    color *= shade;
    // Dark paper has little to darken. It shows its shape by the light it catches:
    // more where it is raised, and along the curve where it turns away.
    float curve = 1.0 - clamp(facing, 0.0, 1.0);
    color += dark * lift * (0.055 + 0.28 * curve * sqrt(curve) + 0.5 * max(lit - 1.0, 0.0)) * (1.0 - 0.6 * self);

    color += grain(gl_FragCoord.xy) * step(0.001, at.z);

    // Edges one pixel soft: the paper's own, and where it curves out of sight.
    vec2 thin = max(vec2(length(ux), length(uy)), vec2(1e-6));
    vec2 near = vec2(1.0 - uv.x, min(uv.y, page.y - uv.y)) / thin;
    float alpha = clamp(near.x + 0.5, 0.0, 1.0) * clamp(near.y + 0.5, 0.0, 1.0);
    vec2 round_ = vec2(uv.x - 1.0, abs(uv.y - page.y * 0.5) - page.y * 0.5) + extra.w;
    if (min(round_.x, round_.y) > 0.0) {
        float far = length(round_);
        near.x = (extra.w - far) / max(dot(round_ / far, thin), 1e-6);
        alpha = clamp(near.x + 0.5, 0.0, 1.0);
    }
    float bent = step(0.0, dot(bend.xy, uv) - bend.z);
    alpha *= mix(1.0, clamp(bend.w * facing * facing * 0.25 / extra.y + 0.25, 0.0, 1.0), bent);
    // The thickness of the sheet, seen at its free edges once it is up.
    float rim = (1.0 - smoothstep(0.6, 1.8, min(near.x, near.y))) * lift;
    color = mix(color, mix(color * 0.80, color + 0.20, dark), rim);
    fragColor = vec4(clamp(color, 0.0, 1.0), 1.0) * alpha * qt_Opacity;
}
