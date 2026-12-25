#version 450
layout(location = 0) flat in uint id;
layout(location = 0) out uvec4 c;
void main() { c = uvec4(uvec2(gl_FragCoord.xy), 10u + id, 255u); }
