#version 450
// Android port: its inside in `fill`, its border (edge pixels wide) in `line`
layout(push_constant) uniform Shape { vec2 a, b, screen; float r, edge; vec4 fill, line; } s;
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;

void main() {
    vec2 ab = s.b - s.a, ap = at - s.a;
    float d = length(ap - ab * clamp(dot(ap, ab) / max(dot(ab, ab), 1e-6), 0.0, 1.0)) - s.r;
    vec4 c = mix(s.line, s.fill, clamp(0.5 - d - s.edge, 0.0, 1.0));
    float a = c.a * clamp(0.5 - d, 0.0, 1.0);
    color = vec4(c.rgb * a, a);
}
