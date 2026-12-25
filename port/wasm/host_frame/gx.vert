#version 460
// One corner of a game triangle. Flat: where the game itself put it. VR (-DVR): its place in the game camera's
// space, seen by each eye. Depth is reversed (nearer is larger): 1 / (256 w), or 1 - z for a picture that goes by Z.
#ifdef VR
#extension GL_EXT_multiview : require
#define COLOUR smooth          // the DS's screen-linear colour is only defined for its own camera
#else
#define COLOUR noperspective
#endif
layout(location = 0) in vec4 i_clip;
layout(location = 1) in vec4 i_view;      // xyz; w: the "equal" depth test's tolerance, or -1 for the sky
layout(location = 2) in vec2 i_uv;
layout(location = 3) in uvec4 i_col;      // rgb 0..255, a: the polygon's alpha 0..31
layout(set = 0, binding = 1) uniform View { mat4 clip[2]; vec4 fade, more, disc; } V;
layout(location = 0) out vec2 o_uv;
layout(location = 1) COLOUR out vec3 o_col;
layout(location = 2) flat out float o_alpha;
#ifdef VR
layout(location = 3) out vec3 o_at;
#endif

void main()
{
#ifdef VR
    // the sky has a direction and no distance, and is behind everything
    vec4 p = V.clip[gl_ViewIndex] * vec4(i_view.xyz, i_view.w < 0.0 ? 0.0 : 1.0);
    p.z = i_view.w < 0.0 ? 1e-7 : (1.0 / 256.0) * (1.0 + i_view.w / max(p.w, 1.0));
    // a rounded model's corner stands out of the flat triangle it was made from, and keeps that one's depth (smooth_emit_grid_cpu)
    if (i_clip.x != 1.0) p.z *= p.w / max((V.clip[gl_ViewIndex] * vec4(i_view.xyz * i_clip.x, 1.0)).w, 0.01);
    if (V.disc.w > 0.0 && i_view.w < 0.0) p = vec4(0.0, 0.0, 2.0, 1.0);      // on the table: no sky
    gl_Position = p;
    o_at = i_view.xyz;
#else
    gl_Position = i_clip;
#endif
    o_uv = i_uv;
    o_col = vec3(i_col.rgb);
    o_alpha = float(i_col.a);
}
