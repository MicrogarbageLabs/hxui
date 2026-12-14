// sdlgpu.frag -- gfx_sdlgpu.c's fragment shader: gfx_gles2.c's, in GLSL 4.50
// for SPIR-V. SDL_GPU's layout: fragment samplers in set 2, uniforms in set 3.
// Masks and YUV planes are one-channel (R8) textures here, so they read .r
// where the GLES2 shader reads .a.
// v_geo: the point relative to the quad's centre, unturned (xy), and the
// quad's half size (zw; an arc's sin and cos of half its sweep).
// v_params: radius (an arc's), stroke, the mode, gray.
// v_extra: the gradient's coordinate (xy), its kind, the edge's softness.
// Modes: 0 rounded rectangle, 1 image, 2 mask, 3 YUV, 4 NV12, 5 ellipse,
// 6 arc (v_uv: round caps, half the width), 7 path triangles (v_uv.x: coverage)
// Public domain (CC0). No warranty.
#version 450

layout(set = 2, binding = 0) uniform sampler2D u_tex;
layout(set = 2, binding = 1) uniform sampler2D u_tex1;   // YUV: the U and V planes; Y is u_tex
layout(set = 2, binding = 2) uniform sampler2D u_tex2;

layout(set = 3, binding = 0) uniform Frag {
    vec4 u_yuv[3];   // rows of R, G, B from (Y, U, V, 1)
    vec4 u_misc;     // x: path triangles under this coverage are dropped; yz: their coverage is y + z * theirs
};

layout(location = 0) in vec4 v_geo;
layout(location = 1) in vec4 v_params;
layout(location = 2) in vec4 v_color;
layout(location = 3) in vec2 v_uv;
layout(location = 4) in vec4 v_color2;
layout(location = 5) in vec4 v_extra;

layout(location = 0) out vec4 o_color;

void main() {
    float m = v_params.z;
    float t = v_extra.z > 1.5 ? length(v_extra.xy) : v_extra.x;
    vec4 c = mix(v_color, v_color2, clamp(t, 0.0, 1.0));
    if (m > 6.5) {
        if (v_uv.x < u_misc.x) discard;
        c *= u_misc.y + u_misc.z * v_uv.x;
    } else if (m > 4.5 || m < 0.5) {
        vec2 p = v_geo.xy;
        float d;
        if (m > 5.5) {                       // an arc about +y
            vec2 sc = v_geo.zw;
            p.x = abs(p.x);
            float ring = abs(length(p) - v_params.x) - v_uv.y;
            if (v_uv.x > 0.5) d = sc.y * p.x > sc.x * p.y ? length(p - sc * v_params.x) - v_uv.y : ring;
            else d = max(ring, length(p - sc * clamp(dot(p, sc), 0.0, v_params.x + v_uv.y + 2.0)) * sign(sc.y * p.x - sc.x * p.y));
        } else if (m > 4.5) {                // an ellipse: the distance, nearly
            float s = max(v_geo.z, v_geo.w);
            vec2 r = v_geo.zw / s, q = p / s;
            float k0 = length(q / r), k1 = length(q / (r * r));
            d = k1 > 1e-5 ? s * k0 * (k0 - 1.0) / k1 : -min(v_geo.z, v_geo.w);
        } else {
            float r = v_params.x;
            vec2 q = abs(p) - v_geo.zw + r;
            d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
        }
        float f = max(v_extra.w, 1.0);
        float a = clamp(0.5 - d / f, 0.0, 1.0);
        if (f > 1.5) a = a * a * (3.0 - 2.0 * a);
        if (v_params.y > 0.0) a *= clamp(d + v_params.y + 0.5, 0.0, 1.0);
        c *= a;
    } else if (m > 2.5) {
        vec4 p = m > 3.5                     // NV12: Y in red; U, V in red, green
            ? vec4(texture(u_tex, v_uv).r, texture(u_tex1, v_uv).rg, 1.0)
            : vec4(texture(u_tex, v_uv).r, texture(u_tex1, v_uv).r, texture(u_tex2, v_uv).r, 1.0);
        c *= vec4(clamp(vec3(dot(p, u_yuv[0]), dot(p, u_yuv[1]), dot(p, u_yuv[2])), 0.0, 1.0), 1.0);
    } else if (m > 1.5) {
        c *= texture(u_tex, v_uv).r;
    } else {
        c *= texture(u_tex, v_uv);
    }
    float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));
    c.rgb = mix(c.rgb, vec3(l * 0.6 + 0.12 * c.a), v_params.w);
    o_color = c;
}
