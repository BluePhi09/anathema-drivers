#version 450
layout(location = 0) flat out uint id;
void main() { vec2 p = vec2(gl_VertexIndex == 1 ? 3.0 : -1.0, gl_VertexIndex == 2 ? 3.0 : -1.0); if (gl_InstanceIndex == 1) p = min(p, vec2(1.0)); id = gl_InstanceIndex; gl_Position = vec4(p, 0.0, 1.0); }
