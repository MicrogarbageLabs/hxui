// sdlgpu_comp.frag -- the UI's frame, premultiplied, as it is.
// Public domain (CC0). No warranty.
#version 450

layout(set = 2, binding = 0) uniform sampler2D u_frame;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main() { o_color = texture(u_frame, v_uv); }
