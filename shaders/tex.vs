#version 330 core
layout(location=0) in vec2 pos;
layout(location=1) in vec2 uv;
uniform mat4 u_proj;
out vec2 v_uv;
void main() {
    v_uv = uv;
    gl_Position = u_proj * vec4(pos, 0.0, 1.0);
}
