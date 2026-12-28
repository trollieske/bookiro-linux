// A leaf held at the spine. Lengths are in page widths, x from the spine, y down
// the page and z towards the reader. The leaf bends around a cylinder whose
// ruling may be askew, and turns about the spine as a whole. Neither stretches
// it. Every turn is told as one from right to left, and the rest is mirrored.
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec4 bend;   // direction across the ruling (xy), where the bend starts, its radius
    vec4 turn;   // angle at the spine, most the bend can reach, the eye's distance; where the
                 // shadow starts down the page
    vec4 page;   // width in pixels, height in widths, 1 or -1 for mirrored, spine in pixels
    vec4 paper;  // colour, and how dark it is
    vec4 extra;  // blank side: -1 the rising one, 1 the other; half a pixel in widths;
                 // page block; how round the outer corners are, in widths
    vec4 span;   // where the shadow can fall, from and to; whether the leaf shades itself
    vec4 rose;   // where the page is in the picture of the rising side: from, and size
    vec4 lands;  // and in the other
};

// Along the leaf's own frame: how far a point d past the start of the bend gets,
// how high, and the slope there.
vec3 profile(float d) {
    if (d <= 0.0) return vec3(d, 0.0, 0.0);
    float r = bend.w, a = min(d / r, turn.y), rest = max(0.0, d - r * turn.y);
    return vec3(r * sin(a) + rest * cos(a), r * (1.0 - cos(a)) + rest * sin(a), a);
}

vec3 aboutSpine(vec3 p) {
    float c = cos(turn.x), s = sin(turn.x);
    return vec3(p.x * c - p.z * s, p.y, p.x * s + p.z * c);
}

vec3 fromSpine(vec3 p) {
    float c = cos(turn.x), s = sin(turn.x);
    return vec3(p.x * c + p.z * s, p.y, p.z * c - p.x * s);
}

vec3 leafPoint(vec2 uv) {
    float d = dot(bend.xy, uv) - bend.z;
    vec3 f = profile(d);
    vec3 p = aboutSpine(vec3(uv + bend.xy * (f.x - d), f.y));
    return vec3(p.xy, max(p.z, 0.0));
}

vec3 leafNormal(vec2 uv) {
    float a = profile(dot(bend.xy, uv) - bend.z).z;
    return aboutSpine(vec3(-bend.xy * sin(a), cos(a)));
}

float soft(float inside, float blur) {
    return smoothstep(-1.0, 1.0, inside / blur);
}

// How much of a light the leaf hides from a point. The light's direction l has
// z = 1, so the ray's length is its height, and a higher leaf gives a softer edge.
// Paper lying on what it would shade hides nothing, so it starts softly at least.
float cover(vec2 uv, float t, float spread, float least) {
    float blur = t * spread + 0.0006;
    return clamp((t - least) / (least + 0.003), 0.0, 1.0) * soft(uv.x, blur) * soft(1.0 - uv.x, blur) * soft(uv.y, blur) * soft(page.y - uv.y, blur);
}

float hidden(vec3 at, vec3 light, float spread, float least) {
    vec3 q = fromSpine(at), l = fromSpine(light);
    vec2 n = bend.xy, m = vec2(-n.y, n.x);
    vec2 o = vec2(dot(n, q.xy) - bend.z, q.z), v = vec2(dot(n, l.xy), l.z);
    vec2 w = vec2(dot(m, q.xy), dot(m, l.xy));
    float r = bend.w, top = turn.y, dark = 0.0, t;
    // The part before the bend.
    if (abs(v.y) > 1e-4) {
        t = -o.y / v.y;
        float d = o.x + v.x * t;
        if (t >= least && d <= 0.0) dark = cover(n * (bend.z + d) + m * (w.x + w.y * t), t, spread, least);
    }
    // The part after it.
    vec2 e = vec2(sin(top), 1.0 - cos(top)) * r, f = vec2(cos(top), sin(top));
    float across = v.x * f.y - v.y * f.x;
    if (abs(across) > 1e-4) {
        vec2 k = e - o;
        t = (k.x * f.y - k.y * f.x) / across;
        float d = (k.x * v.y - k.y * v.x) / across;
        if (t >= least && d >= 0.0) dark = max(dark, cover(n * (bend.z + r * top + d) + m * (w.x + w.y * t), t, spread, least));
    }
    // The bend itself.
    vec2 g = o - vec2(0.0, r);
    float vv = dot(v, v), b = dot(g, v) / vv, side = (g.x * v.y - g.y * v.x) / sqrt(vv);
    float in2 = r * r - side * side;
    if (in2 > 0.0) {
        float h = sqrt(in2 / vv);
        for (int i = 0; i < 2; ++i) {
            t = i == 0 ? -b - h : -b + h;
            vec2 p = g + v * t;
            float a = atan(p.x, -p.y);
            if (a < 0.0) a += 6.2831853;
            if (t >= least && a <= top) dark = max(dark, cover(n * (bend.z + r * a) + m * (w.x + w.y * t), t, spread, least));
        }
    }
    // Its outline has no paper's edge, so it is softened here.
    vec2 p = g - v * b;
    float a = atan(p.x, -p.y);
    if (a < 0.0) a += 6.2831853;
    if (-b >= least) {
        float blur = -b * spread + 0.0006, out_ = abs(side) - r;
        float rim = smoothstep(0.0, 0.25, a) * (1.0 - smoothstep(top - 0.25, top, a));
        float s = soft(-out_, blur);
        dark = out_ < 0.0 ? dark * mix(1.0, s, rim)
                          : max(dark, rim * s * cover(n * (bend.z + r * a) + m * (w.x - w.y * b), -b, spread, least));
    }
    return dark;
}

vec3 keyLight() { return vec3(-0.26 * page.z, -0.34, 1.0); }

// Half a step of noise, so that a slow change of light shows no bands.
float grain(vec2 p) {
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return (fract((q.x + q.y) * q.z) - 0.5) / 255.0;
}
