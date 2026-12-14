// sdlgpu_comp.vert -- one triangle over the whole viewport, for compositing
// the UI's frame (hxu_sdlgpu_composite). Texture (0, 0) is the top left.
// Public domain (CC0). No warranty.
#version 450

layout(location = 0) out vec2 v_uv;

void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    v_uv = p;
    gl_Position = vec4(p * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
}
