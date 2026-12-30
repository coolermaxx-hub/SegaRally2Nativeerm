#version 460
// Android port: the sun's shadow map without the lighting shader (R3DRenderer::sort_light). Same
// positions as r3d.vert (its lens is the plain matrix in the shadow pass).
layout(location = 0) in vec3 in_pos;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_color;
layout(location = 4) in uint in_tex;
layout(location = 5) in uint in_flags;
layout(location = 7) in uint in_replace;
layout(location = 8) in vec3 in_prev;

layout(push_constant) uniform Viewport {
    mat4 proj;
    vec4 sun, fog_color, params, quality;
} vp;

layout(location = 0) out vec2 uv;
layout(location = 1) out float alpha;
layout(location = 2) flat out uint flags;
layout(location = 3) flat out uint replace;
layout(location = 4) flat out uint tex;

void main() {
    uv = in_uv;
    alpha = in_color.a;
    flags = in_flags;
    replace = in_replace;
    tex = in_tex;
    gl_Position = vp.proj * vec4(mix(in_prev, in_pos, vp.quality.w), 1.0);
}
