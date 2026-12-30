#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require
// Android port: compose.frag for a phone's graphics chip, for the picture as a phone shows it
// (R3DRenderer::record_compose: no bloom, HDR lighting, sharpening, FXAA or speed blur, plain
// 2D pixels). The same picture; what it leaves out, of work done for every pixel of the screen:
//  - the layers behind the 3D only where the 3D leaves them to be seen;
//  - the HUD, its letters and pictures only in the 8x8 cells that hold some (mark_cells,
//    scenes.h: the third byte of a cell's first texel: 1 pixels, 2 pictures);
//  - the smoothing of the 2D pixels is one filtered sample, not four and their mixing.
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0) uniform sampler2D scene3d;
layout(set = 0, binding = 1) uniform sampler2D layer2d_front;   // (filtered: set_light)
layout(set = 0, binding = 2) uniform sampler2D layer2d_back;
layout(set = 0, binding = 3) uniform sampler2D overlays[256];
#define ATMOSPHERE_BINDING 4
#define ATMOSPHERE_NOISE overlays[0]   // (R3DRenderer::light_noise)
#include "../../src/video/shaders/atmosphere.glsl"
layout(set = 0, binding = 5) uniform sampler2D text_atlas;
layout(set = 0, binding = 6) uniform sampler2D text_cells;
layout(set = 0, binding = 9) uniform sampler2D sky_coords;

layout(push_constant) uniform Compose {   // (compose.frag)
    vec2 scale;
    vec2 offset;
    vec2 sharpen;
    vec2 window;
    vec2 layer2d;
    vec2 filter2d;
    vec4 hud;
    vec4 sky;
    vec4 effects;
    vec4 motion;
    vec4 drawn;
} pc;

const vec2 SIZE_2D = vec2(496.0, 384.0);
const float BACK_MARGIN = 440.0;
const vec2 SIZE_BACK = vec2(496.0 + 2.0 * BACK_MARGIN, 384.0);
const float SIDE_COLUMN = 3.5;
const int TEXT_CELL_TEXELS = 4, OVERLAY_ROW = 48, ATLAS_COLS = 16;
const float ATLAS_SLOT = 80.0, ATLAS_PAD = 8.0, ATLAS_CELL = 64.0;

// sharp_pixels: each 2D pixel a solid block, blended with its neighbour over one pixel of the window
mediump vec4 sharp_pixels(sampler2D layer, vec2 pos, vec2 size) {
    pos -= 0.5;
    vec2 i = floor(pos);
    vec2 f = clamp((pos - i - 0.5) * max(pc.filter2d.y, 1.0) + 0.5, 0.0, 1.0);
    return textureLod(layer, (i + f + 0.5) / size, 0.0);
}

// compose.frag's replacement_pictures, over an opaque picture; at: 2D pixels
mediump vec3 pictures(mediump vec3 under, vec2 at, bool below_3d) {
    int count = int(texelFetch(text_cells, ivec2(0, OVERLAY_ROW), 0).r * 255.0 + 0.5);
    for (int i = 0; i < count; i++) {
        vec4 rect = round(texelFetch(text_cells, ivec2(1 + 2 * i, OVERLAY_ROW), 0) * 255.0) * 8.0;
        vec2 r = (at - rect.xy) / (rect.zw - rect.xy);
        if (any(lessThan(r, vec2(0.0))) || any(greaterThanEqual(r, vec2(1.0)))) continue;
        vec4 info = texelFetch(text_cells, ivec2(2 + 2 * i, OVERLAY_ROW), 0);
        if ((info.g > 0.5) != below_3d) continue;
        mediump float cover = 1.0;
        if (info.b * 255.0 > 0.5) {   // a lit state: only in the cells marked with its slot
            ivec2 cell = clamp(ivec2(at / 8.0), ivec2(0), ivec2(SIZE_2D) / 8 - 1);
            vec4 mark = texelFetch(text_cells, ivec2(cell.x * TEXT_CELL_TEXELS + 1, cell.y), 0);
            if (mark.a < 0.5 || abs(mark.r - info.r) > 0.5 / 255.0) continue;
            vec4 seg = texelFetch(text_cells, ivec2(cell.x * TEXT_CELL_TEXELS + 2, cell.y), 0);
            bool numbered = false;
            if (seg.a > 0.5) {   // lit where the segment map's number is up to the last lit one
                uint map = uint(seg.r * 255.0 + 0.5), last = uint(seg.b * 255.0 + 0.5);
                ivec2 size = textureSize(overlays[nonuniformEXT(map)], 0);
                vec2 quarter = 0.25 / (max(pc.filter2d.y, 1e-3) * (rect.zw - rect.xy));
                int lit = 0, counted = 0;
                for (int k = 0; k < 4; k++) {
                    ivec2 t = clamp(ivec2((r + quarter * vec2((k & 1) * 2 - 1, (k & 2) - 1)) * vec2(size)), ivec2(0), size - 1);
                    uint n = uint(texelFetch(overlays[nonuniformEXT(map)], t, 0).r * 255.0 + 0.5);
                    if (n == 0u) continue;
                    counted++;
                    lit += int(n <= last);
                }
                numbered = counted > 0;
                if (numbered) cover = float(lit) / float(counted);
                if (cover <= 0.0) continue;
            }
            uint blocks = uint(mark.g * 255.0 + 0.5) << 8 | uint(mark.b * 255.0 + 0.5);
            ivec2 block = clamp(ivec2((at - vec2(cell) * 8.0) / 2.0), ivec2(0), ivec2(3));
            if (!numbered && blocks != 0u && ((blocks >> uint(block.y * 4 + block.x)) & 1u) == 0u) continue;
        }
        // (its size on the screen worked out: what lies beside a picture's edge has no neighbour to take it from)
        uint slot = uint(info.r * 255.0 + 0.5);
        vec2 texels = vec2(textureSize(overlays[nonuniformEXT(slot)], 0)) / ((rect.zw - rect.xy) * max(pc.filter2d.y, 1e-3));
        mediump vec4 o = textureLod(overlays[nonuniformEXT(slot)], r, max(log2(max(texels.x, texels.y)), 0.0));
        o.a *= cover;
        under = mix(under, clamp(o.rgb + pc.hud.z, 0.0, 1.0), o.a);
    }
    return under;
}

// compose.frag's front_layer over c; at: 2D pixels; info: the cell's first texel
mediump vec3 front_layer(mediump vec3 c, vec2 at, ivec2 cell, vec4 info) {
    if (info.a < 0.5) {
        mediump vec4 f = sharp_pixels(layer2d_front, at, SIZE_2D);
        return c * (1.0 - f.a) + f.rgb;
    }
    mediump vec4 f = sharp_pixels(layer2d_front, at, SIZE_2D);
    ivec2 t = ivec2(cell.x * TEXT_CELL_TEXELS, cell.y);
    int slot = int(info.r * 255.0 + 0.5) + 256 * int(info.g * 255.0 + 0.5);
    vec2 corner = vec2(slot % ATLAS_COLS, slot / ATLAS_COLS) * ATLAS_SLOT + ATLAS_PAD;
    float lod = max(log2(ATLAS_CELL / 8.0 / max(pc.filter2d.y, 1e-3)), 0.0);
    mediump vec4 g = textureLod(text_atlas, (corner + clamp(at / 8.0 - vec2(cell), 0.0, 1.0) * ATLAS_CELL) / vec2(textureSize(text_atlas, 0)), lod);
    mediump vec4 top = texelFetch(text_cells, t + ivec2(1, 0), 0), bottom = texelFetch(text_cells, t + ivec2(2, 0), 0), edge = texelFetch(text_cells, t + ivec2(3, 0), 0);
    mediump float ea = g.g * edge.a, fa = g.r * top.a;
    f = f * (1.0 - ea) + vec4(edge.rgb, 1.0) * ea;
    f = f * (1.0 - fa) + vec4(mix(top.rgb, bottom.rgb, g.b), 1.0) * fa;
    return c * (1.0 - f.a) + f.rgb;
}

void main() {
    vec2 p = (uv - pc.offset) / pc.scale;
    if (any(lessThan(p, vec2(0.0))) || any(greaterThan(p, vec2(1.0)))) {
        color = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    mediump vec4 s = textureLod(scene3d, pc.drawn.x < 1.0 ? min(p * pc.drawn.xy, pc.drawn.zw) : p, 0.0);
    vec2 q = vec2((p.x - pc.layer2d.x) / pc.layer2d.y, p.y);
    float x = q.x * 496.0, row = p.y * 384.0;
    bool inside_43 = p.x >= pc.layer2d.x && p.x <= pc.layer2d.x + pc.layer2d.y;
    float qx = q.x < 0.0 ? SIDE_COLUMN : q.x > 1.0 ? 496.0 - SIDE_COLUMN : clamp(x, 0.5, 495.5);
    mediump vec3 c = s.rgb;
    if (s.a < 1.0) {   // the layers behind (the sky)
        mediump vec3 back = vec3(0.0);
        if (pc.hud.w > 0.5 || inside_43) {
            vec2 b = vec2(x + BACK_MARGIN, row);
            if (pc.motion.x > 0.0) {   // between game frames: part of the way back to where they were
                vec4 m = texelFetch(sky_coords, ivec2(clamp(int(row), 0, 383), int(SIZE_BACK.y) + 1), 0);
                if (m.b > 0.5) b -= (m.rg * 255.0 - 128.0) * pc.motion.x;
            }
            b.x = clamp(b.x, 0.5, SIZE_BACK.x - 0.5);
            back = sharp_pixels(layer2d_back, b, SIZE_BACK).rgb;
        }
        if (inside_43) back = pictures(back, vec2(qx, row), true);
        if (atm.scroll_fog.a > 0.0) {   // the original's scroll fog over them
            vec2 ndc = p * 2.0 - 1.0;
            back = scroll_fog(back, p, atm.view.x != 0.0 && atm.view.y != 0.0
                                           ? mist_light(vec3((ndc.x + atm.view.z) / atm.view.x, (ndc.y + atm.view.w) / atm.view.y, -1.0)) : vec3(1.0));
        }
        c += back * (1.0 - s.a);
    }
    if (atm.view.x != 0.0) {   // the stages' little more contrast
        mediump vec3 k = clamp(c, 0.0, 1.0);
        c = mix(c, k * k * (3.0 - 2.0 * k), 0.22);
    }
    // The HUD's place: in a race its groups stand in the corners (compose.frag, main)
    vec2 at = vec2(qx, row);
    bool any_there = true;
    if (pc.hud.x > 0.0) {
        uint split = uint(pc.motion.w);
        float xl = x + pc.hud.x, xr = x - pc.hud.x;
        bool bottom = row >= 264.0;
        float to_left = row < 200.0 ? float(split & 0xFFu) * 2.0 : bottom ? float(split >> 16 & 0xFFu) * 2.0 : 0.0;
        float to_right = row < 128.0 ? float(split >> 8 & 0xFFu) * 2.0 : bottom ? to_left : 0.0;
        if (to_right <= 0.0) to_right = 496.0;
        if (to_left > 0.0 || to_right < 496.0) {
            if (xl >= 0.0 && xl < to_left) at.x = max(xl, 0.5);
            else if (xr >= to_right && xr < 496.0) at.x = min(xr, 495.5);
            else any_there = x >= to_left && x < to_right;
        }
    }
    if (any_there) {
        ivec2 cell = clamp(ivec2(at / 8.0), ivec2(0), ivec2(61, 47));
        vec4 info = texelFetch(text_cells, ivec2(cell.x * TEXT_CELL_TEXELS, cell.y), 0);
        uint holds = uint(info.b * 255.0 + 0.5);
        if ((holds & 2u) != 0u) c = pictures(c, at, false);
        if ((holds & 1u) != 0u) c = front_layer(c, at, cell, info);
    }
    // Picture settings from the menu: saturation, then gamma
    if (pc.effects.y != 1.0) c = mix(vec3(dot(c, vec3(0.2126, 0.7152, 0.0722))), c, pc.effects.y);
    c = clamp(c, 0.0, 1.0);
    if (pc.effects.z != 1.0) c = pow(c, vec3(1.0 / pc.effects.z));
    color = vec4(c, 1.0);
}
