// Copyright Contributors to the OpenColorIO Project.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
// * Redistributions of source code must retain the above copyright
//   notice, this list of conditions and the following disclaimer.
// * Redistributions in binary form must reproduce the above copyright
//   notice, this list of conditions and the following disclaimer in the
//   documentation and/or other materials provided with the distribution.
// * Neither the name of the copyright holder nor the names of its
//   contributors may be used to endorse or promote products derived from
//   this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

// ACES 2.0 output transform, SDR 100 nit Rec.709, D65. Adapted from
// https://github.com/AcademySoftwareFoundation/OpenColorIO/tree/v2.5.0
// (BSD-3-Clause above), FixedFunctionOpGPU.cpp. tools/aces2.py specifies
// the exact processor. The display transfer function follows grading.
//
// J is lightness, M colourfulness and h hue. Compress J and M at constant h.
// The two small reference tables describe the Rec.709 cusp and the maximum
// M reachable in the working gamut. Both wrap with a guard entry at each end.
struct HueSample { float hue, J, M, gammaInv, reach; };
layout(std430, binding = 0) readonly buffer AcesHues { HueSample hues[]; };

vec3 cuspAt(int i) {
    return vec3(hues[i].J, hues[i].M, hues[i].gammaInv);
}

vec3 acesCusp(float h, out float reach) {
    int i = int(h) + 1;
    reach = mix(hues[i].reach, hues[i+1].reach, fract(h));
    // Only the cusp grid is irregular, by less than half a degree.
    int lo = h < hues[i].hue ? i-1 : (h > hues[i+1].hue ? i+1 : i);
    float t = (h - hues[lo].hue) / (hues[lo+1].hue - hues[lo].hue);
    return mix(cuspAt(lo), cuspAt(lo+1), t);
}

const float J_EXP = 1.13705599, INV_J_EXP = 0.879464149;

float acesTone(float achromatic) {
    float a = 0.0323680267 * achromatic;
    float y = pow(27.13 * a / (1.0 - a), 1.0 / 0.42);
    float f = 1.04710376 * pow(y / (y + 0.730092137), 1.15);
    float l = pow(0.793700572 * f * f / (f + 0.04), 0.42);
    return 100.0 * pow(l / (27.13 + l) * 30.8946857, J_EXP);
}

float toe(float x, float limit, float k, float b) {
    if (x > limit) return x;
    b = max(b, 0.001);
    float a = length(vec2(k, b));
    float v = x * (limit + a) / (limit + b);
    return 0.5 * (v - a + sqrt(max(0.0, (v-a)*(v-a) + 4.0*b*v)));
}

float acesChroma(float J, float M, float mapped, vec2 direction, float reach) {
    float c = direction.x, s = direction.y;
    float norm = 77.13305155
        + dot(vec3(c, 2.0*c*c - 1.0, 4.0*c*c*c - 3.0*c), vec3(11.3413216, 16.4698636, 7.88421822))
        + dot(vec3(s, 2.0*c*s, 3.0*s - 4.0*s*s*s), vec3(14.6651879, -6.37257804, 9.19412771));
    float n = mapped / 100.0;
    float limit = pow(n, INV_J_EXP) * reach / norm;
    float m = M * pow(mapped / J, INV_J_EXP) / norm;
    m = limit - toe(limit - m, limit - 0.001, (1.0 - n) * 1.3, sqrt(n*n + 0.005));
    return norm * toe(m, limit, n * 2.4, 1.0 - n);
}

// Where the compression line through (J,M) meets the neutral axis.
float intersectJ(float J, float M, float focus, float gain) {
    float m = M / gain, a = m / focus;
    float b = J < focus ? 1.0 - m : 1.0 + m + 100.0*a;
    float c = J < focus ? J : 100.0*m + J;
    float det = b*b + (J < focus ? 4.0 : -4.0) * a*c;
    return 2.0*c / (b + sqrt(max(0.0, det)));
}

vec2 acesGamut(float J, float M, vec3 cusp, float reach) {
    if (M <= 0.0) return vec2(J, 0.0);
    float focus = mix(cusp.x, 34.096539, min(1.0, 1.3 - cusp.x / 100.0));
    float threshold = mix(cusp.x, 100.0, 0.3);
    float boost = max(0.0, log((100.0 - threshold) / max(0.0001, 100.0 - J)) / log(10.0));
    float gain = 135.0 * (1.0 + boost*boost);
    float j = intersectJ(J, M, focus, gain);
    float pivot = intersectJ(cusp.x, cusp.y, focus, gain);
    float slope = (j < focus ? j : 100.0-j) * (j - focus) / (focus * gain);

    // Smooth join of the lower and upper boundaries of the display gamut.
    float low = pivot * pow(j / pivot, 0.877192974) / (cusp.x / cusp.y - slope);
    float high = cusp.y * (100.0 - pivot) * pow(max(0.0, (100.0 - j) / (100.0 - pivot)), cusp.z)
                 / (slope * cusp.y + 100.0 - cusp.x);
    float w = 0.12 * cusp.y;
    float t = max(w - abs(low - high), 0.0) / w;
    float boundary = min(low, high) - t*t*t*w / 6.0;
    if (boundary <= 0.0) return vec2(J, 0.0);
    float maxM = 100.0 * pow(j / 100.0, INV_J_EXP) / (100.0 / reach - slope);
    float start = max(boundary / maxM, 0.75) * boundary;
    if (start < boundary && M > start) {
        float scale = (maxM - start) / ((maxM - start) / (boundary - start) - 1.0);
        M = start + (M - start) / (1.0 + (M - start) / scale);
    }
    return vec2(j + M*slope, M);
}

vec3 aces2(vec3 rgb) {
    vec3 ap1 = mat3(0.613097402, 0.0701937225, 0.0206155929,
                    0.339523146, 0.916353879, 0.109569773,
                    0.0473794514, 0.0134523985, 0.869814634) * rgb;
    vec3 ap0 = mat3(0.695452241, 0.0447945634, -0.00552588256,
                    0.140678696, 0.859671118, 0.00402521031,
                    0.163869062, 0.0955343182, 1.001500672) * clamp(ap1, 0.0, 1024.0);
    vec3 lms = mat3(0.445181042, 0.123734146, 0.0117007261,
                    0.34964928, 0.613643706, 0.0280607939,
                    -0.00112973212, 0.0563228019, 0.753939033) * ap0;
    vec3 f = pow(abs(lms), vec3(0.42));
    vec3 a = mat3(20.25881, 15480.0, 1720.0,
                  10.129405, -16887.2734, 1720.0,
                  0.506470263, 1407.27271, -3440.0) * (sign(lms) * f / (27.13 + f));
    float mapped = acesTone(max(a.x, 0.0));
    if (mapped <= 0.0) return vec3(0.0);
    if (mapped >= 100.0) return vec3(1.0);

    float M = length(a.yz);
    vec2 direction = M > 0.0 ? a.yz / M : vec2(1.0, 0.0);
    float hue = mod(degrees(atan(direction.y, direction.x)), 360.0);
    float reach;
    vec3 cusp = acesCusp(min(hue, 359.99997), reach);
    float J = 100.0 * pow(a.x, J_EXP);
    M = acesChroma(J, M, mapped, direction, reach);
    vec2 jm = acesGamut(mapped, M, cusp, reach);

    a = vec3(pow(jm.x / 100.0, INV_J_EXP), jm.y * direction);
    vec3 response = mat3(0.0323680267, 0.0323680267, 0.0323680267,
                         2.07657631e-5, -4.10250432e-5, -1.01296409e-5,
                         1.3260621e-5, -1.20174373e-5, -0.000290076074) * a;
    f = min(abs(response), vec3(0.99));
    lms = sign(response) * pow(27.13 * f / (1.0 - f), vec3(1.0 / 0.42));
    return clamp(mat3(7.45048571, -1.4750675, 0.0106288502,
                      -6.1301837, 3.11835742, -0.31857267,
                      -0.0603808537, -0.383369029, 1.56786489) * lms, 0.0, 1.0);
}
