#version 450
// Android port: one shape of the on-screen controls, a line from a to b (or a
// point) grown by r, in pixels of the picture
layout(push_constant) uniform Shape { vec2 a, b, screen; float r, edge; vec4 fill, line; } s;
layout(location = 0) out vec2 at;

void main() {
    vec2 lo = min(s.a, s.b) - s.r - 1.5, hi = max(s.a, s.b) + s.r + 1.5;
    at = mix(lo, hi, vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1));
    gl_Position = vec4(at / s.screen * 2.0 - 1.0, 0.0, 1.0);
}
