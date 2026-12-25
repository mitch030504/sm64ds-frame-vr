#version 460
// One pixel as ntr/gx.cpp draws it; the model is hal/gpu_raster.hlsl (shade_full, fog_apply).
#ifdef VR
#define COLOUR smooth
#else
#define COLOUR noperspective
#endif
layout(constant_id = 0) const int PASS = 0;     // 0 opaque  1 a translucent polygon's translucent pixels
                                                // 2 its opaque ones  3 shadow  4 depth and stencil only
layout(constant_id = 1) const int TOON = 0;     // 1 toon  2 highlight
layout(constant_id = 2) const bool SMOOTH = false;
layout(constant_id = 3) const bool FOG = false;
layout(location = 0) in vec2 i_uv;
layout(location = 1) COLOUR in vec3 i_col;
layout(location = 2) flat in float i_alpha;
#ifdef VR
layout(location = 3) in vec3 i_at;
#endif
layout(set = 0, binding = 0) uniform Tables {
    vec4 toon[32];      // rgb 0..255, a: blend with the next one
    vec4 fogp;          // 2^shift, offset, W's scale (0: the picture goes by Z)
    vec4 fogc;          // rgb 0..255
    vec4 fogt[9];       // 34 densities
} T;
#ifdef VR
layout(set = 0, binding = 1) uniform View { mat4 clip[2]; vec4 fade, more, disc; } V;      // the whole view's fade: times a, plus rgb
#endif
layout(set = 1, binding = 0) uniform sampler2D tex;
layout(location = 0) out vec4 o_col;

vec4 texel()
{
#ifdef VR
    // Texels stay square but their edges are one screen pixel soft; far away the mip levels take over.
    vec2 size = vec2(textureSize(tex, 0)), p = i_uv * size;
    vec2 dx = dFdx(i_uv), dy = dFdy(i_uv), f = max(fwidth(p), 1e-5);
    vec2 s = floor(p + 0.5), q = s + clamp((p - s) / f, -0.5, 0.5);
    vec4 t = textureGrad(tex, mix(q, p, step(1.0, f)) / size, dx, dy);
    return t;
#else
    return textureLod(tex, i_uv, 0.0);
#endif
}

void main()
{
#ifdef VR
    if (V.disc.w > 0.0 && distance(i_at, V.disc.xyz) > V.disc.w) discard;
#endif
    vec4 t = texel();
    float ta = floor(t.a * 255.0 + 0.5);
    float sa = min(floor((i_alpha * ta + 127.0) / 255.0), 31.0);
    if (PASS != 3 && ta < 0.5) discard;
    if (PASS == 1 && sa > 30.5) discard;
    if (PASS == 2 && sa < 30.5) discard;
    vec3 v = i_col, e = vec3(0.0);
    if (TOON != 0) {
        float r = i_col.r * (31.0 / 255.0);
        if (SMOOTH) {
            float k = clamp(r, 0.0, 31.0);
            int i = min(int(k), 30);
            float f = k - float(i);
            e = T.toon[i].a > 0.5 ? mix(T.toon[i].rgb, T.toon[i + 1].rgb, f) : f < 0.5 ? T.toon[i].rgb : T.toon[i + 1].rgb;
        } else {
            e = T.toon[clamp(int(r + 0.5), 0, 31)].rgb;
        }
        v = TOON == 1 ? e : i_col.rrr;
    }
    vec3 c = floor(v * t.rgb + 0.5);
    if (TOON == 2) c += floor(e + 0.5);
    c = clamp(c, 0.0, 255.0);
    if (FOG) {
        float dep = T.fogp.z > 0.0 ? T.fogp.z / gl_FragCoord.w : (1.0 - gl_FragCoord.z) * 16777215.0;
        float z = floor(clamp(dep, 0.0, 16777215.0)) - T.fogp.y;
        float k = z < 0.0 ? 0.0 : min(floor(z / 4.0) * T.fogp.x / 131072.0, 32.0);
        int id = int(k);
        float d = floor(mix(T.fogt[id >> 2][id & 3], T.fogt[(id + 1) >> 2][(id + 1) & 3], k - float(id)) + 0.001);
        if (d >= 127.0) d = 128.0;
        c = floor((c * (128.0 - d) + T.fogc.rgb * d) / 128.0);
    }
    c /= 255.0;
#ifdef VR
    c = c * V.fade.a + V.fade.rgb;
    if (V.more.x > 0.0) {                       // fast: the edges go dark
        float in_ = mix(1.3, 0.5, V.more.x);
        c *= 1.0 - smoothstep(in_, in_ + 0.4, length(gl_FragCoord.xy * V.more.yz - 1.0));
    }
#endif
    // alpha is the blend's weight, and that the 3D drew here at all: never quite 0 where it did
    if (PASS == 1) o_col = vec4(c, max(sa / 31.0, 1.0 / 255.0));
    else if (PASS == 3) o_col = vec4(c, ta < 0.5 ? 0.0 : max(sa / 31.0, 1.0 / 255.0));
    else o_col = vec4(c, 1.0);
}
