#version 430 core
// Line-space accumulation, step 3: widen the unit-width lines towards the
// quad pipeline's cross-section and add them to the accumulation buffer.
//
// The kernel has no negative taps: a sharper fit exists, but next to a beam
// hundreds of times brighter than its surroundings any negative lobe shows as
// a dark fringe.

uniform sampler2D uImage; // fixed-point units, with a border of uMargin pixels
uniform int uMargin;
uniform float uInvScale;
uniform float uCentre;
uniform float uEdge;

out vec4 FragColor;

void main() {
    ivec2 at = ivec2(gl_FragCoord.xy) + uMargin;
    vec3 sum = uCentre * texelFetch(uImage, at, 0).rgb +
               uEdge * (texelFetch(uImage, at + ivec2(1, 0), 0).rgb + texelFetch(uImage, at - ivec2(1, 0), 0).rgb +
                        texelFetch(uImage, at + ivec2(0, 1), 0).rgb + texelFetch(uImage, at - ivec2(0, 1), 0).rgb);
    FragColor = vec4(sum * uInvScale, 1.0);
}
