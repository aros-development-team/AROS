#version 450

layout(location = 0) out vec2 v_uv;

void main() {
    // Fullscreen triangle covering Vulkan NDC [-1, 1]^2 (top-left (-1,-1) -> UV (0,0))
    const vec2 pos[3] = vec2[](
        vec2(-1.0, -1.0),
        vec2( 3.0, -1.0),
        vec2(-1.0,  3.0)
    );
    vec2 p = pos[gl_VertexIndex];
    gl_Position = vec4(p, 0.0, 1.0);
    v_uv = p * 0.5 + 0.5;
}
