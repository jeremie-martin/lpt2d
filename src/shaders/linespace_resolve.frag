#version 430 core
// Line-space accumulation, step 3: widen the unit-width lines to the quad
// pipeline's cross-section and add them to the accumulation buffer.

uniform sampler2D uImage; // fixed-point units, with a border of uMargin pixels
uniform int uMargin;
uniform float uInvScale;
uniform float uKernel[25];

out vec4 FragColor;

void main() {
    ivec2 at = ivec2(gl_FragCoord.xy) + uMargin;
    vec3 sum = vec3(0.0);
    for (int dy = -2; dy <= 2; dy++)
        for (int dx = -2; dx <= 2; dx++)
            sum += uKernel[(dy + 2) * 5 + dx + 2] * texelFetch(uImage, at + ivec2(dx, dy), 0).rgb;
    FragColor = vec4(max(sum, 0.0) * uInvScale, 1.0);
}
