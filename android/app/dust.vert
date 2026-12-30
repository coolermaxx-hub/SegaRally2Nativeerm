#version 460
#extension GL_GOOGLE_include_directive : require
// Android port: the dust, spray, snow and flying earth behind the wheels (DUST: ENHANCED,
// r3d_dust.cpp): all of a puff that is the same for each of its pixels, or changes evenly
// across it, worked out at its corners. dust.frag has the rest.
layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec3 in_nrm;      // towards the eye
layout(location = 2) in vec2 in_uv;       // -1 .. 1 across the particle
layout(location = 3) in vec4 in_color;
layout(location = 4) in uint in_tex;      // kind in bits 0-1, 2 a solid lump, 3 snow, 4 the player's car's, a seed in 8-23
layout(location = 5) in uint in_flags;
layout(location = 6) in vec3 in_params;   // its age 0..1, fog, a puff's radius or a clod's length over its width
layout(location = 7) in uint in_replace;  // a puff: the eye's height over the ground it was raised from (a float's bits)
layout(location = 8) in vec3 in_prev;     // position in the previous game frame

layout(push_constant) uniform Viewport {
    mat4 proj;
    vec4 sun;
    vec4 fog_color;
    vec4 params;
    vec4 quality;
} vp;
#define ATMOSPHERE_BINDING 2
#include "../../src/video/shaders/atmosphere.glsl"

layout(location = 0) out vec2 uv;
layout(location = 1) out vec4 noise_at;       // a puff: its big and its fine billows' places in the noise; a lump: its edge's
layout(location = 2) out vec2 thick;          // its opacity; a puff: its height over the ground, in the depth it fades over
// Its colour is base + (shade + sunny * how much of the sun a spot takes) * how dark the spot is
layout(location = 3) flat out vec3 base;
layout(location = 4) flat out vec3 shade;
layout(location = 5) flat out vec3 sunny;
layout(location = 6) flat out vec4 sun_age;   // a puff: towards the sun as seen from it (right, up, to the eye); age. Others: length over width in x
layout(location = 7) flat out uint kind;      // 0 a puff, 1 a lump, 2 a drop

void main() {
    vec3 pos = mix(in_prev, in_pos, vp.quality.w);
    mat4 lens = vp.proj;   // (r3d.vert: the previous image's in its empty places)
    if (vp.proj[0][3] >= 1.0) lens[0][1] = 0.0, lens[0][2] = 0.0, lens[0][3] = 0.0, lens[1][0] = 0.0, lens[1][2] = 0.0;
    gl_Position = lens * vec4(pos, 1.0);
    uv = in_uv;

    bool puff = (in_tex & 3u) == 0u, own = (in_tex & 16u) != 0u, snow = (in_tex & 8u) != 0u;
    float seed = float((in_tex >> 8) & 0xFFFFu) * (1.0 / 65535.0), t = in_params.x, left = 1.0 - t;
    float sun = vp.sun.w, ambient = vp.params.x;
    if (atm.sunlight.z > 0.0) sun *= atm.sunlight.x, ambient *= atm.sunlight.y;   // (clear outdoor scenes, as the world is lit)
    // (not in the eye's face: r3d.frag)
    float fade = puff ? (own ? smoothstep(0.5, 2.5, -pos.z) : smoothstep(0.8, 4.0, -pos.z)) : smoothstep(0.8, 2.2, -pos.z);
    vec3 dark, bright;   // its colour out of the sun and in it
    if (puff) {
        kind = 0u;
        vec3 eye = normalize(in_nrm), up = atm.axes[1].xyz;
        float turn = seed * 6.2831853 + (seed - 0.5) * t * 2.5, cs = cos(turn), sn = sin(turn);
        vec2 q = vec2(cs * in_uv.x + sn * in_uv.y, cs * in_uv.y - sn * in_uv.x), from = vec2(seed * 7.31, seed * 3.77);
        // its big billows, and finer ones that drift across them as it ages
        noise_at = vec4(q * 0.11 + from + vec2(t * 0.05, 0.0), q * 0.24 + from.yx - vec2(0.0, t * 0.09));
        vec3 rx = normalize(cross(up, eye) + vec3(1e-3, 0.0, 0.0)), ux = cross(eye, rx);
        vec3 L = length(vp.sun.xyz) > 0.01 ? vp.sun.xyz : up;
        sun_age = vec4(dot(rx, L), dot(ux, L), dot(eye, L), t);
        float through = pow(max(-dot(eye, L), 0.0), 5.0), lit = sun * (snow ? 1.0 : 0.6);   // (against the sun the cloud glows)
        vec3 own_color = in_color.rgb * (0.9 + 0.2 * fract(seed * 7.31));
        const vec3 WARM = vec3(1.0, 0.97, 0.91);
        dark = own_color * (vec3(ambient) + lit * (WARM * 0.3 + 0.45 * through));
        bright = dark + own_color * lit * WARM * 0.8;
        thick.x = in_color.a * left * sqrt(sqrt(left)) * fade;
        // into the ground: soft over a third of its size
        thick.y = (uintBitsToFloat(in_replace) + dot(pos, up)) / clamp(in_params.z * 0.35, 0.1, 0.4);
    } else {
        sun_age = vec4(max(in_params.z, 1.0), 0.0, 0.0, t);
        thick = vec2(fade, 1.0);
        noise_at = vec4(in_uv * 0.13 + vec2(seed * 5.7, seed * 9.1), 0.0, 0.0);
        if ((in_tex & 4u) != 0u) {   // a lump of earth, or of snow
            kind = 1u;
            dark = in_color.rgb * (snow ? ambient + sun * 0.9 : ambient + sun * 0.4);
        } else {                      // a drop's streak
            kind = 2u;
            dark = in_color.rgb * (ambient + sun * 0.85);
            thick.x *= (1.0 - smoothstep(0.75, 1.0, t)) / mix(1.0, sun_age.x, 0.5);
        }
        bright = dark;
    }
    // The fog and the haze, which only mix a colour with others: what they make of
    // no light at all, and of the colours above, gives all in between
    float fog = in_params.y * clamp(vp.params.z - pos.z * vp.params.y, 0.0, 1.0);
    vec3 mist = fog > 0.0 ? vp.fog_color.rgb * vp.fog_color.a * mist_light(pos) : vec3(0.0);
    base = mix(vec3(0.0), mist, fog), dark = mix(dark, mist, fog), bright = mix(bright, mist, fog);
    if (atm.haze.a > 0.0)
        base = distance_haze(base, pos, fog), dark = distance_haze(dark, pos, fog), bright = distance_haze(bright, pos, fog);
    shade = dark - base, sunny = bright - dark;
}
