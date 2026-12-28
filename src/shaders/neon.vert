#version 430 core

layout(location = 0) in vec4 aEnds;
uniform vec2 uResolution;
uniform vec4 uProfile; // white radius and peak, halo reach and relative softening

flat out vec2 start;
flat out vec2 along;
flat out float extent;

void main() {
    start = aEnds.xy;
    vec2 delta = aEnds.zw - start;
    extent = length(delta);
    if (extent == 0.0) {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }
    along = delta / extent;
    float margin = max(uProfile.x, uProfile.z) + 0.5;
    float x = (gl_VertexID & 1) == 0 ? -margin : extent + margin;
    float y = gl_VertexID < 2 ? -margin : margin;
    vec2 pixel = start + along * x + vec2(-along.y, along.x) * y;
    gl_Position = vec4(2.0 * pixel / uResolution - 1.0, 0.0, 1.0);
}
