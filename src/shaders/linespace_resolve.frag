#version 430 core
// Line-space accumulation, step 3: add the gathered image to the accumulation
// buffer.

uniform sampler2D uImage; // fixed-point units, with a border of uMargin pixels
uniform int uMargin;
uniform float uInvScale;

out vec4 FragColor;

void main() {
    FragColor = vec4(texelFetch(uImage, ivec2(gl_FragCoord.xy) + uMargin, 0).rgb * uInvScale, 1.0);
}
