#version 430 core
// One direction of a gaussian blur, onto an image that may be smaller in that direction (glow.cpp).
// Every texel is a weighted sum over the source about its own place, so the result does not depend
// on how the source's pixels fall on the smaller image's. Beyond its borders the source is mirrored.

in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D uSource; // GL_MIRRORED_REPEAT
uniform vec2 uAlong;       // (1, 0) across, (0, 1) down
uniform float uSigma;      // in texels of the source

void main() {
    float size = dot(vec2(textureSize(uSource, 0)), uAlong);
    float at = dot(TexCoord, uAlong) * size - 0.5; // texel i is at i
    vec3 sum = vec3(0.0);
    float weights = 0.0;
    for (float i = ceil(at - 4.0 * uSigma), last = at + 4.0 * uSigma; i <= last; ++i) {
        float t = (i - at) / uSigma, weight = exp(-0.5 * t * t);
        sum += weight * textureLod(uSource, mix(TexCoord, vec2((i + 0.5) / size), uAlong), 0.0).rgb;
        weights += weight;
    }
    FragColor = vec4(sum / weights, 1.0);
}
