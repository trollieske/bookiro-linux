// How light falls on a page lying still. d is the distance from the spine and
// w the width of the page, both in logical pixels. x multiplies the paper, y is
// light added to it. BookPaper.qml has the same sums for the software renderer.
vec2 paperLight(float d, float w, float bright) {
    float g = clamp(w * 0.075, 9.0, 46.0);
    float dip = exp(-d / (g * 0.42));
    float hill = (d - 1.7 * g) / (1.15 * g);
    return vec2(1.0 - mix(0.55, 0.34, bright) * dip - 0.014 * smoothstep(0.55 * w, w, d),
                mix(0.020, 0.008, bright) * exp(-hill * hill));
}

// Light that has been between two pages comes out a little warmer.
vec3 paperShade(float x) {
    return pow(vec3(x), vec3(0.86, 1.0, 1.18));
}

float paperHash(vec2 p) {
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}

float paperCloud(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(paperHash(i), paperHash(i + vec2(1, 0)), f.x),
               mix(paperHash(i + vec2(0, 1)), paperHash(i + vec2(1, 1)), f.x), f.y);
}

// The tooth of the paper, in device pixels. It also keeps the shading from banding.
float paperTooth(vec2 p) {
    return (paperHash(p) - 0.5) * 0.010 + (paperCloud(p * vec2(0.11, 0.31)) - 0.5) * 0.007;
}
