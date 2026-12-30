#version 460
#extension GL_EXT_nonuniform_qualifier : require
// Android port: the dust, spray, snow and flying earth behind the wheels (DUST: ENHANCED,
// r3d_dust.cpp), as r3d.frag's dust() draws them but for a phone's graphics chip: many
// see-through puffs lie over each other, so each pixel of one must cost next to nothing.
//  - the billows come from a small picture of noise (light_noise, r3d_renderer.cpp), read
//    twice, in place of six rounds of noise worked out for every pixel;
//  - a puff fades where it goes into the ground by its own height over it (r3d_dust.cpp),
//    so the depth behind it need not be read;
//  - its light, the fog and the haze are worked out once for each puff (dust.vert).
layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 noise_at;
layout(location = 2) in mediump vec2 thick;
layout(location = 3) flat in mediump vec3 base;
layout(location = 4) flat in mediump vec3 shade;
layout(location = 5) flat in mediump vec3 sunny;
layout(location = 6) flat in mediump vec4 sun_age;
layout(location = 7) flat in uint kind;

layout(set = 0, binding = 1) uniform sampler2D replacements[];
layout(constant_id = 1) const uint NOISE = 0u;   // the noise picture's place
layout(location = 0) out mediump vec4 out_color;
layout(location = 2) out mediump vec4 out_glow;

void main() {
    mediump float r2 = dot(uv, uv), t = sun_age.w, a;
    mediump vec3 c;
    if (kind == 0u) {
        if (r2 >= 1.0) discard;
        mediump float n = textureLod(replacements[nonuniformEXT(NOISE)], noise_at.xy, 0.0).r;
        mediump float n2 = textureLod(replacements[nonuniformEXT(NOISE)], noise_at.zw, 0.0).g;
        mediump float r = sqrt(r2);
        mediump float body = (1.0 - smoothstep(0.35, 1.0, r + (n - 0.5) * 0.9)) * (1.0 - smoothstep(0.75, 1.0, r));
        mediump float wisp = smoothstep(0.65 * t - 0.2, 0.65 * t + 0.3, n2 + (1.0 - r) * 0.35);
        a = body * wisp * mix(0.7, 1.0, smoothstep(0.3, 0.7, n2)) * clamp(thick.y, 0.0, 1.0);
        // lit as a ball would be, roughened by its billows; the light wraps far round it
        mediump vec3 N = normalize(vec3(uv + (vec2(n, n2) - 0.5) * 0.7, sqrt(1.0 - r2) * 0.8 + 0.15));
        mediump float wrap = 0.5 + 0.5 * dot(N, sun_age.xyz);
        c = base + (shade + sunny * (wrap * wrap)) * ((1.0 - 0.14 * body * body) * (0.82 + 0.28 * n2));
    } else {
        mediump float aspect = sun_age.x, d = length(vec2(max(abs(uv.x) * aspect - (aspect - 1.0), 0.0), uv.y));
        if (kind == 1u) {   // a lump of earth, or of snow, with a ragged edge; it shrinks away at the end
            mediump float lump = textureLod(replacements[nonuniformEXT(NOISE)], noise_at.xy, 0.0).g - 0.5;
            mediump float edge = 0.72 - 0.3 * smoothstep(0.7, 1.0, t) + 0.5 * lump, aa = max(fwidth(d), 0.02);
            a = 1.0 - smoothstep(edge - aa, edge + aa, d);
            c = base + shade * (0.75 - 0.25 * d);
        } else {            // a drop's streak
            a = 1.0 - smoothstep(0.55, 1.0, d);
            c = base + shade * (1.0 - 0.35 * d * d);
        }
    }
    a *= thick.x;
    if (a < 1.0 / 255.0) discard;
    out_color = vec4(min(c, vec3(1.0)), a);
    out_glow = vec4(0.0, 0.0, 0.0, a);
}
