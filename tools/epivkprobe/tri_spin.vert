#version 450

layout(push_constant) uniform Push {
    float angle;
} pc;

layout(location = 0) out vec3 vColor;

const vec2 POS[3] = vec2[3](
    vec2( 0.0, -0.65),
    vec2( 0.60,  0.55),
    vec2(-0.60,  0.55)
);

const vec3 COL[3] = vec3[3](
    vec3(1.0, 0.1, 0.1),
    vec3(0.1, 1.0, 0.1),
    vec3(0.1, 0.3, 1.0)
);

void main() {
    vec2 p = POS[gl_VertexIndex];
    float c = cos(pc.angle);
    float s = sin(pc.angle);
    vec2 r = vec2(p.x * c - p.y * s, p.x * s + p.y * c);
    gl_Position = vec4(r, 0.0, 1.0);
    vColor = COL[gl_VertexIndex];
}
