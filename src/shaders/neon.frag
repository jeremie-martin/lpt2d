#version 430 core

// Each fragment adds the integral along ONE chord. Ends are the limits
// of integration. There are no caps to double up at a joint.
flat in vec2 start;
flat in vec2 along;
flat in float extent;
uniform vec4 uProfile;
uniform vec3 uTint;
out vec4 FragColor;

// Normalized primitive of (1-u^2)^3 across a chord of the core disc.
float white(float u) {
    u = clamp(u, -1.0, 1.0);
    float v = u*u;
    return (35.0 / 32.0) * u * (1.0 + v * (-1.0 + v * (0.6 - v / 7.0)));
}

// Distances in reaches. Integrate (1-r^2)^3 / (r^2+h^2) on the part
// inside the disc. With q=x^2+d^2+h^2, A=1+h^2 this is
// A^3/q - 3 A^2 + 3 A q - q^2. Take the difference of angles in
// one atan, even on a short piece far from the pixel.
float halo(float x, float end, float d, float h) {
    float halfChord = sqrt(max(0.0, 1.0 - d*d));
    float lo = max(x, -halfChord), hi = min(end, halfChord);
    if (hi <= lo) return 0.0;
    float s2 = d*d + h*h, s = sqrt(s2), a = 1.0 + h*h;
    float span = hi - lo;
    float angle = atan(s * span, s2 + lo * hi);
    float m = 0.5 * (hi + lo), b = 0.5 * span;
    float x2 = m*m + b*b / 3.0;
    float x4 = m*m*m*m + 2.0*m*m*b*b + b*b*b*b / 5.0;
    float poly = -3.0*a*a + (3.0*a - s2)*s2 + (3.0*a - 2.0*s2)*x2 - x4;
    return max(0.0, a*a*a * angle / s + span * poly);
}

void main() {
    vec2 v = start - gl_FragCoord.xy;
    float x = dot(v, along), end = x + extent;
    float d = dot(v, vec2(-along.y, along.x));
    float radius = uProfile.x, reach = uProfile.z;
    float core = 0.0;
    float q = 1.0 - d*d / (radius*radius);
    if (q > 0.0 && x < radius && end > -radius) {
        float halfChord = radius * sqrt(q);
        float coverage = white(end / halfChord) - white(x / halfChord);
        core = uProfile.y * q*q*q * sqrt(q) * max(0.0, coverage);
    }
    FragColor = vec4(vec3(core) + uTint * halo(x / reach, end / reach, d / reach, uProfile.w), 1.0);
}
