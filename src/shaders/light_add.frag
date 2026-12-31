#version 430 core

// Each input holds one source's ray sum in white-normalised XYZ. Apply its
// power and sample count before adding it to the other sources, before the look.
layout(binding = 0) uniform sampler2D uLight;
uniform float uGain;
out vec3 light;

void main() {
    light = uGain * texelFetch(uLight, ivec2(gl_FragCoord.xy), 0).rgb;
}
