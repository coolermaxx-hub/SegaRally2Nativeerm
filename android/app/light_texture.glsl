// Android port: r3d.frag's reading of the Real3D's textures, with the least work for a
// phone's graphics chip. The same texels, weights and mip levels, but
//  - the four texels of a bilinear sample come from one textureGather (one by one only
//    where the texture's edge falls between them) and are decoded together;
//  - sizes are powers of two, so wrapping is a mask and not a division (phone chips have
//    none for whole numbers: each took twenty-odd steps, four for each texel);
//  - no tables or arrays, which went through memory;
//  - the second mip level is read in the middle of the way between two levels only.
// Wants: texture_ram, r3d_texture.glsl. fl: the polygon's flags, tx: its texture word.
#ifndef LIGHT_TEXTURE_GLSL
#define LIGHT_TEXTURE_GLSL

ivec2 light_wrap(ivec2 c, ivec2 s, uint fl) {   // wrap() for both axes; s: powers of two
    ivec2 turned = -ivec2(notEqual(c & s, ivec2(0))) & -ivec2((fl & MIRROR_U) != 0u, (fl & MIRROR_V) != 0u);
    return (c ^ turned) & (s - 1);
}

ivec2 light_place(ivec2 b, ivec2 c) { return ivec2((b.x + c.x) & 2047, (b.y & 1024) | ((b.y + c.y) & 1023)); }

// decode() of four texels at once
void light_decode(uvec4 t, uint fmt, out mediump vec4 r, out mediump vec4 g, out mediump vec4 b, out mediump vec4 a) {
    if (fmt == 0u) {
        r = vec4((t >> 10) & 31u) * (1.0 / 31.0);
        g = vec4((t >> 5) & 31u) * (1.0 / 31.0);
        b = vec4(t & 31u) * (1.0 / 31.0);
        a = vec4(lessThan(t, uvec4(0x8000u)));
    } else if (fmt == 7u) {
        r = vec4(t >> 12) * (1.0 / 15.0);
        g = vec4((t >> 8) & 15u) * (1.0 / 15.0);
        b = vec4((t >> 4) & 15u) * (1.0 / 15.0);
        a = vec4(t & 15u) * (1.0 / 15.0);
    } else {   // one brightness, of 4 or 8 bits
        bool bytes = fmt == 5u || fmt == 6u;
        uint shift = fmt < 5u ? 4u * fmt - 4u : bytes ? 8u * fmt - 40u : 4u * fmt - 32u;
        uint most = bytes ? 255u : 15u;
        uvec4 l = (t >> shift) & most;
        r = g = b = vec4(l) * (bytes ? 1.0 / 255.0 : 1.0 / 15.0);
        a = fmt < 5u ? vec4((t >> (shift ^ 4u)) & 15u) * (1.0 / 15.0) : vec4(notEqual(l, uvec4(most)));
    }
}

// Where bilinear() reads at st (level-0 texels) of a mip level: the four texels in
// textureGather's order and their weights
void light_texels(uint tx, uint fl, vec2 st, int level, out uvec4 t, out mediump vec4 w) {
    ivec2 base = ivec2(int(tx & 2047u), int((tx >> 11) & 2047u));
    ivec2 b = ivec2(2048 - (2048 >> level) + (base.x >> level), (base.y & 1024) | (1024 - (1024 >> level) + ((base.y & 1023) >> level)));
    ivec2 s = max((ivec2(32) << ivec2(int((tx >> 22) & 7u), int((tx >> 25) & 7u))) >> level, ivec2(1));
    vec2 p = st * (1.0 / float(1 << level)) - 0.5;
    vec2 whole = floor(p);
    mediump vec2 f = p - whole;
    ivec2 i0 = ivec2(whole), last = s - 1;
    ivec2 c0 = light_wrap(i0, s, fl);
    if (all(notEqual(i0 & last, last))) {   // side by side, or in a mirrored repetition the other way round
        bvec2 turned = bvec2((fl & MIRROR_U) != 0u && (i0.x & s.x) != 0, (fl & MIRROR_V) != 0u && (i0.y & s.y) != 0);
        f = mix(f, 1.0 - f, turned);
        t = textureGather(texture_ram, vec2(light_place(b, c0 - ivec2(turned)) + 1) * (1.0 / 2048.0), 0);
    } else {   // at the texture's edge, which blends into the next repetition or does not
        ivec2 i1 = i0 + 1;
        bvec2 blends = bvec2((fl & (SMOOTH_U | ALPHA_TEST)) == SMOOTH_U, (fl & (SMOOTH_V | ALPHA_TEST)) == SMOOTH_V);
        ivec2 first = ivec2(floor(p + 0.5)) & ~last;   // the repetition the sample falls in
        c0 = light_place(b, light_wrap(mix(clamp(i0, first, first + last), i0, blends), s, fl));
        ivec2 c1 = light_place(b, light_wrap(mix(clamp(i1, first, first + last), i1, blends), s, fl));
        t = uvec4(texelFetch(texture_ram, ivec2(c0.x, c1.y), 0).r, texelFetch(texture_ram, c1, 0).r,
                  texelFetch(texture_ram, ivec2(c1.x, c0.y), 0).r, texelFetch(texture_ram, c0, 0).r);
    }
    w = vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));
}

// sample_texture's filter for a texture of the texture RAM: its colour, not multiplied by its alpha
mediump vec4 light_texture(uint tx, uint fl, vec2 at, vec2 dx, vec2 dy, float max_aniso) {
    uint fmt = tx >> 28;
    ivec2 sides = ivec2(int((tx >> 22) & 7u), int((tx >> 25) & 7u));
    vec2 size = vec2(ivec2(32) << sides);
    vec2 st = at * size;
    dx *= size, dy *= size;
    int first = 0, levels = 1, taps = 1;
    mediump float more = 0.0;   // the next level's share
    vec2 along = vec2(0.0);
    if (max_aniso >= 1.0) {
        float lx = dot(dx, dx), ly = dot(dy, dy);
        float most = max(lx, ly), least = min(lx, ly);
        // (the second tap where the pixel is half as long again as it is wide)
        if (max_aniso >= 2.0 && most > 2.25 * least) {
            taps = 2;
            along = (lx > ly ? dx : dy) * 0.5;
            most *= 0.25;
        }
        float lod = clamp(0.5 * log2(max(most, 1e-6)), 0.0, float(min(sides.x, sides.y) + 4));
        first = int(lod);
        more = clamp((lod - float(first)) * 2.0 - 0.5, 0.0, 1.0);
        if (more > 0.0) levels = 2;
    }
    bool opaque = (fl & (TEX_ALPHA | ALPHA_TEST)) == 0u;
    st -= along * 0.5;
    mediump vec4 sum = vec4(0.0);
    for (int i = 0; i < taps * levels; i++) {
        bool second = i >= taps;
        uvec4 t;
        mediump vec4 w, r, g, b, a;
        light_texels(tx, fl, st + along * float(i & (taps - 1)), second ? first + 1 : first, t, w);
        light_decode(t, fmt, r, g, b, a);
        w *= second ? more : 1.0 - more;
        if (!opaque) w *= a;   // (the colour of see-through texels must not bleed into the edges)
        sum += vec4(dot(r, w), dot(g, w), dot(b, w), dot(w, vec4(1.0)));
    }
    if (opaque) return vec4(sum.rgb * (taps == 2 ? 0.5 : 1.0), 1.0);
    mediump float alpha = sum.a * (taps == 2 ? 0.5 : 1.0);
    // (all solid is solid, whatever the weights' last digits: r3d.frag asks for 1 exactly)
    return vec4(sum.a > 0.0 ? sum.rgb / sum.a : vec3(0.0), alpha > 0.995 ? 1.0 : alpha);
}
#endif
