#version 330 core
layout(location=0) in vec3 pos;
layout(location=1) in vec4 rgba;
uniform mat4 u_proj;
uniform float u_fcoef;
out vec4 v_rgba;
void main() {
    v_rgba = rgba;
    vec4 p = u_proj * vec4(pos, 1.0);
    if (u_fcoef > 0.0 && p.w > 0.0) {
        float zndc = clamp(log2(1.0 + p.w) * u_fcoef - 1.0, -1.0, 1.0);
        p.z = zndc * p.w;
    }
    gl_Position = p;
}
