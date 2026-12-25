#version 460
// one triangle over everything
layout(location = 0) out vec2 o_uv;
void main()
{
    o_uv = vec2(gl_VertexIndex == 1 ? 2.0 : 0.0, gl_VertexIndex == 2 ? 2.0 : 0.0);
    gl_Position = vec4(o_uv * 2.0 - 1.0, 0.5, 1.0);
}
