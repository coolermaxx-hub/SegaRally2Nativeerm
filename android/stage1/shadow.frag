#version 460
#extension GL_EXT_nonuniform_qualifier : require
// Android port: which texels of a cut-out picture (leaves, fences) cast a shadow: the tests of
// r3d.frag's shadow pass and nothing else. Only for replacement pictures: Renderer::sort_shadows.
layout(location = 0) in vec2 uv;
layout(location = 1) in float alpha;
layout(location = 2) flat in uint flags;
layout(location = 3) flat in uint replace;

layout(set = 0, binding = 1) uniform sampler2D replacements[];

const uint ALPHA_TEST = 2u, MIRROR_U = 4u, MIRROR_V = 8u, TEX_ALPHA = 512u;   // r3d_texture.glsl

void main() {
    vec2 dx = dFdx(uv), dy = dFdy(uv), u = uv;
    if ((flags & MIRROR_U) != 0u) { float m = mod(u.x, 2.0); u.x = m > 1.0 ? 2.0 - m : m; }
    if ((flags & MIRROR_V) != 0u) { float m = mod(u.y, 2.0); u.y = m > 1.0 ? 2.0 - m : m; }
    float a = textureGrad(replacements[nonuniformEXT(replace & 0xFFFFu)], u, dx, dy).a;
    if ((flags & ALPHA_TEST) != 0u && a < 32.0 / 255.0) discard;
    a *= alpha;
    if (a < 1.0 / 32.0 || ((flags & TEX_ALPHA) != 0u && a < 1.0)) discard;
}
