#version 460
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require
// Android port: which texels of a cut-out surface (leaves, fences) cast a shadow: the tests of
// r3d.frag's shadow pass on the texture's alpha, and nothing else (R3DRenderer::sort_light).
layout(location = 0) in vec2 uv;
layout(location = 1) in float alpha;
layout(location = 2) flat in uint flags;
layout(location = 3) flat in uint replace;
layout(location = 4) flat in uint tex;

layout(set = 0, binding = 0) uniform usampler2D texture_ram;
layout(set = 0, binding = 1) uniform sampler2D replacements[];

#include "../../src/video/shaders/r3d_texture.glsl"

const int MIP_X[12] = int[](0, 1024, 1536, 1792, 1920, 1984, 2016, 2032, 2040, 2044, 2046, 2047);
const int MIP_Y[11] = int[](0, 512, 768, 896, 960, 992, 1008, 1016, 1020, 1022, 1023);

// r3d.frag's bilinear sample of the nearest mip level, its alpha alone
float texel_alpha(vec2 dx, vec2 dy) {
    ivec2 base = ivec2(int(tex & 2047u), int((tex >> 11) & 2047u));
    ivec2 size = ivec2(32 << int((tex >> 22) & 7u), 32 << int((tex >> 25) & 7u));
    uint fmt = (tex >> 28) & 15u;
    float across = max(min(length(dx * vec2(size)), length(dy * vec2(size))), 0.5 * max(length(dx * vec2(size)), length(dy * vec2(size))));
    int level = clamp(int(log2(max(across, 1.0)) + 0.5), 0, max(findMSB(min(size.x, size.y)) - 1, 0));
    ivec2 b = ivec2(MIP_X[level] + (base.x >> level), (base.y & 1024) | (MIP_Y[level] + ((base.y & 1023) >> level)));
    ivec2 s = max(size >> level, ivec2(1));
    vec2 p = uv * vec2(size) / float(1 << level) - 0.5;
    ivec2 i0 = ivec2(floor(p)), i1 = i0 + 1;
    vec2 f = p - vec2(i0);
    bvec2 smooth_edge = (flags & ALPHA_TEST) != 0u ? bvec2(false) : bvec2((flags & SMOOTH_U) != 0u, (flags & SMOOTH_V) != 0u);
    ivec2 first = ivec2(floor((p + 0.5) / vec2(s))) * s;
    for (int k = 0; k < 2; k++)
        if (!smooth_edge[k]) {
            i0[k] = clamp(i0[k], first[k], first[k] + s[k] - 1);
            i1[k] = clamp(i1[k], first[k], first[k] + s[k] - 1);
        }
    vec4 a;
    for (int k = 0; k < 4; k++) {
        ivec2 c = ivec2((k & 1) != 0 ? i1.x : i0.x, (k & 2) != 0 ? i1.y : i0.y);
        c = ivec2(wrap(c.x, s.x, (flags & MIRROR_U) != 0u), wrap(c.y, s.y, (flags & MIRROR_V) != 0u));
        a[k] = decode(texelFetch(texture_ram, ivec2((b.x + c.x) & 2047, (b.y & 1024) | ((b.y + c.y) & 1023)), 0).r, fmt).a;
    }
    return mix(mix(a.x, a.y, f.x), mix(a.z, a.w, f.x), f.y);
}

void main() {
    vec2 dx = dFdx(uv), dy = dFdy(uv), u = uv;
    float a;
    if (replace != 0u) {
        if ((flags & MIRROR_U) != 0u) { float m = mod(u.x, 2.0); u.x = m > 1.0 ? 2.0 - m : m; }
        if ((flags & MIRROR_V) != 0u) { float m = mod(u.y, 2.0); u.y = m > 1.0 ? 2.0 - m : m; }
        a = textureGrad(replacements[nonuniformEXT(replace & 0xFFFFu)], u, dx, dy).a;
    } else {
        a = texel_alpha(dx, dy);
    }
    if ((flags & ALPHA_TEST) != 0u && a < 32.0 / 255.0) discard;
    a *= alpha;
    if (a < 1.0 / 32.0 || ((flags & TEX_ALPHA) != 0u && a < 1.0)) discard;
}
