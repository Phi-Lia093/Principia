#version 330 core
layout(location=0) in vec3 pos;
uniform mat4 u_proj;
uniform float u_fcoef;
uniform vec3 u_center;
uniform float u_radius;
uniform float u_radius2;
out vec3 v_pos;
out vec3 v_center;
out float v_radius;
out float v_radius2;
void main() {
    v_pos = pos;
    v_center = u_center;
    v_radius = u_radius;
    v_radius2 = u_radius2;
    vec4 p = u_proj * vec4(pos, 1.0);
    float zndc = clamp(log2(1.0 + p.w) * u_fcoef - 1.0, -1.0, 1.0);
    p.z = zndc * p.w;
    gl_Position = p;
}
