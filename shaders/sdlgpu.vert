// sdlgpu.vert -- gfx_sdlgpu.c's vertex shader: gfx_gles2.c's, in GLSL 4.50
// for SPIR-V. SDL_GPU's layout: vertex uniforms in set 1.
// Public domain (CC0). No warranty.
#version 450

layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec4 a_geo;
layout(location = 2) in vec4 a_params;
layout(location = 3) in vec4 a_color;
layout(location = 4) in vec2 a_uv;
layout(location = 5) in vec4 a_color2;
layout(location = 6) in vec4 a_extra;

layout(set = 1, binding = 0) uniform Xf { vec4 u_xf; };   // target px to clip space

layout(location = 0) out vec4 v_geo;
layout(location = 1) out vec4 v_params;
layout(location = 2) out vec4 v_color;
layout(location = 3) out vec2 v_uv;
layout(location = 4) out vec4 v_color2;
layout(location = 5) out vec4 v_extra;

void main() {
    v_geo = a_geo; v_params = a_params; v_color = a_color; v_uv = a_uv; v_color2 = a_color2; v_extra = a_extra;
    gl_Position = vec4(a_pos * u_xf.xy + u_xf.zw, 0.0, 1.0);
}
