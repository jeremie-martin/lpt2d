#version 430 core
// The display stage: from the light of a pixel to its 8-bit colour. `Look` (scene.h) says what
// each number is for; tests/_render.py has the same steps in NumPy, which the tests hold this to.
//
// The same program also draws what glow.frag spreads (uExcess): what is brighter than white.

in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D uLight;    // accumulated light in white-normalised XYZ, or denoised in linear sRGB; top row first
uniform mat3 uToLight;       // from that to light as RenderSession::read_light() gives it
uniform sampler2D uBodies;   // what glowing bodies and neon add to that, in the same colours
uniform bool uAnyGlows;      // whether there are any
uniform bool uAnyFills;
uniform sampler2D uFill;     // the fills, in colours the display can show
uniform vec3 uExposure;      // 2^stops including white balance
uniform vec2 uZones;         // shadow and highlight stops
uniform vec2 uGrade;         // largest handle displacement in quarters, strength of white balance
uniform vec4 uCurve[4];      // Bezier controls for each quarter, in sqrt luminance
uniform vec3 uShadowTone, uHighlightTone; // zero-luminance colour offsets
uniform float uDepth;
uniform float uColor;
uniform int uStyle; // FilmStyle in scene.h
uniform float uStyleGain;
uniform float uWhite;
uniform float uWhiteSoftness;
uniform sampler2D uSpread[5]; // the excess, spread by each of the gaussians of glow.h ...
uniform float uGlow[5];       // ... and how much of each is added; all 0 without glow
uniform vec3 uBackground;
uniform float uOpacity;
uniform bool uExcess;

const vec3 LUMINANCE = vec3(0.2126, 0.7152, 0.0722);

// How far a colour goes from the grey of its luminance, where 1 is the edge of what the display
// shows: as far as it asked up to 1 - EASE, then ever more slowly, and at 1 + EASE it stands on the
// edge. Cut off there instead, a spectrum has lines and lumps where one channel reaches it.
const float EASE = 0.25;
float easing(float share) { // what to multiply the distance by
    float late = clamp(share - (1.0 - EASE), 0.0, 2.0 * EASE);
    return late == 0.0 ? 1.0 : min(share, 1.0 + EASE) / share - late * late / (4.0 * EASE * share);
}

// A saturated spectral colour lies outside the sRGB gamut and has a negative component: it is
// moved towards grey of the same luminance until it has none.
vec3 intoGamut(vec3 light) {
    float grey = max(dot(light, LUMINANCE), 0.0);
    float share = (grey - min(light.r, min(light.g, light.b))) / max(grey, 1e-12);
    return max(grey + (light - grey) * easing(share), 0.0);
}

// At a corner the limiting channel changes. A hard max there can draw a
// line after lifting a saturated colour. Round the intersection over width w,
// first for two tied channels, then for all three. Both joins are quadratic
// with zero initial slope. Film fades this out with the grade. The other
// styles need some rounding even ungraded, especially near pure blue.
float gamutShare(vec3 share, float grade) {
    float hi = max(share.r, max(share.g, share.b));
    if (uStyle == 0 && grade == 0.0) return hi;
    float lo = min(share.r, min(share.g, share.b));
    float mid = max(min(share.r, share.g), min(max(share.r, share.g), share.b));
    float w = mix(uStyle == 0 ? 0.0 : 0.1, 0.4, smoothstep(0.0, 0.4, grade));
    float two = max(0.0, w - (hi - mid));
    float three = max(0.0, w - (hi - lo) - (mid - lo));
    return hi + (3.0 * two * two + three * three) / max(12.0 * w, 1e-20);
}

// The light and the fill of this pixel, exposed: 1 is the display's white. Kept within what the
// steps that follow can square.
vec3 exposed() {
    vec2 at = vec2(TexCoord.x, 1.0 - TexCoord.y);
    vec3 light = uToLight * texture(uLight, at).rgb;
    if (uAnyGlows) light += texture(uBodies, at).rgb; // all the light together, and then into the gamut
    vec3 c = (intoGamut(light) + (uAnyFills ? texture(uFill, at).rgb : vec3(0.0))) * uExposure;
    return min(mix(c, vec3(0.0), isnan(c)), 1e10);
}

// A small image enlarged without a trace of its pixels: the cubic B-spline through its texels,
// as four bilinear samples. Glow (glow.cpp) allows for the blur it adds.
vec3 enlarged(sampler2D image, vec2 uv) {
    vec2 size = vec2(textureSize(image, 0));
    vec2 at = uv * size - 0.5, f = fract(at), g = 1.0 - f;
    at -= f;
    vec2 w0 = g * g * g / 6.0, w3 = f * f * f / 6.0;
    vec2 low = w0 + (4.0 - 6.0 * f * f + 3.0 * f * f * f) / 6.0, high = 1.0 - low; // of texels 0 and 1, 2 and 3
    vec2 a = (at + 0.5 - w0 / low) / size, b = (at + 1.5 + w3 / high) / size;
    return low.y * (low.x * texture(image, a).rgb + high.x * texture(image, vec2(b.x, a.y)).rgb) +
           high.y * (low.x * texture(image, vec2(a.x, b.y)).rgb + high.x * texture(image, b).rgb);
}

// Troy Sobotka's AgX Base for sRGB, https://github.com/sobotka/AgX
// (a66ad4b, config.ocio) and AgX-S2O3/generate_config.py. No licence
// stated upstream. Independent evaluation of the published maths, no
// copied LUT. Kraken inset, log allocation and default hyperbolic contrast.
// Undo the config's 2.2 display exponent to grade in linear RGB.
vec3 agx(vec3 rgb) {
    vec3 inset = mat3(0.8424790623, 0.0423282423, 0.0423756549,
                      0.0784336000, 0.8784686365, 0.0784336000,
                      0.0792237451, 0.0791661275, 0.8791429738) * rgb;
    vec3 x = clamp((log2(max(inset, 1e-10)) + 12.47393) / 16.499999, 0.0, 1.0);
    const float pivot = 10.0 / 16.5;
    vec3 d = 2.0 * (x - pivot);
    bvec3 shoulder = greaterThanEqual(d, vec3(0.0));
    vec3 p = mix(vec3(3.0), vec3(3.25), shoulder);
    // k = 0.5^(-p) - |d at endpoint|^(-p) so the ends land at 0 and 1.
    vec3 k = mix(vec3(7.438484375), vec3(7.34342112), shoulder);
    return pow(clamp(0.5 + d / pow(1.0 + k * pow(abs(d), p), 1.0 / p), 0.0, 1.0), vec3(2.2));
}

// Khronos PBR Neutral specification (2024 The Khronos Group Inc., CC BY 4.0)
// https://github.com/KhronosGroup/ToneMapping/tree/main/PBR_Neutral
// In linear Rec.709. Remove the neutral pedestal, then compress the peak.
vec3 neutral(vec3 c) {
    float x = min(c.r, min(c.g, c.b));
    c -= x <= 0.08 ? x - x*x / 0.16 : 0.04;
    float peak = max(c.r, max(c.g, c.b));
    if (peak <= 0.76) return c;
    float compressed = 1.0 - 0.24*0.24 / (peak - 0.52);
    float chroma = 1.0 / (1.0 + 0.15 * (peak - compressed));
    return compressed * mix(vec3(1.0), c / peak, chroma);
}

vec3 aces2(vec3 rgb); // aces2.glsl

vec3 develop(vec3 c) {
    if (uStyle == 0) {
        // Film drives strong light on to white before the toe. Orange passes through yellow.
        float stops = log2(max(dot(c, LUMINANCE), 1e-6)) - log2(uWhite);
        c *= exp2(2.5 * smoothstep(0.0, 1.0, stops / uWhiteSoftness + 0.4));
    }

    // Dim light sinks, by its share of itself and the depth: it is never cut to zero.
    c *= c / (c + max(uDepth, 1e-5));
    if (uStyle == 1) return agx(c * uStyleGain);
    if (uStyle == 2) return aces2(c * uStyleGain);
    if (uStyle == 3) return neutral(c * uStyleGain);

    c = 0.18 * pow(c / 0.18, vec3(1.05));

    // One curve per channel, which reaches white near uWhite: y / (1 + y^8)^(1/8), written for
    // y > 1 so that y^8 cannot overflow.
    vec3 y = c * (1.0 + c / uWhite / uWhite) / (1.0 + c);
    vec3 under = min(y, 1.0), over = 1.0 / max(y, 1.0);
    c = mix(under / pow(1.0 + pow(under, vec3(8.0)), vec3(0.125)), 1.0 / pow(1.0 + pow(over, vec3(8.0)), vec3(0.125)),
            greaterThan(y, vec3(1.0)));
    return c;
}

void main() {
    vec3 c = exposed();
    float most = max(c.r, max(c.g, c.b));
    if (uExcess) { // no pixel gives more than about 40 times white: one caustic does not light the frame
        FragColor = vec4(max(c - 1.0, 0.0) * min(1.0, 40.0 / max(most, 1e-6)), 1.0);
        return;
    }
    for (int i = 0; i < 5; ++i)
        if (uGlow[i] > 0.0) c += uGlow[i] * enlarged(uSpread[i], TexCoord);

    // Separate stops of gain either side of 1/4 white. Even at full travel
    // the gain falls by less than one stop per stop: brighter stays brighter.
    float grade = length(uGrade);
    if (uZones != vec2(0.0)) {
        float ev = log2(max(dot(c, LUMINANCE), 1e-6));
        float gain = uZones.x * (1.0 - smoothstep(-6.0, -2.0, ev)) + uZones.y * smoothstep(-2.0, 3.0, ev);
        c *= exp2(gain);
        grade += abs(gain);
    }

    c = develop(min(c, 1e12));

    // Colour, then into what the display can show, along the line to grey.
    vec3 grey = vec3(clamp(dot(c, LUMINANCE), 0.0, 1.0));
    vec3 away = (c - grey) * uColor;
    if (uGrade.x > 0.0) {
        float x = sqrt(grey.r) * 4.0;
        int i = min(int(x), 3);
        float t = x - float(i), s = 1.0 - t;
        float v = dot(uCurve[i], vec4(s*s*s, 3.0*s*s*t, 3.0*s*t*t, t*t*t));
        // Keep the ratios of the channels. The one gamut roll-off below
        // also takes care of colours pushed outside it by a lift.
        away *= v * v / max(grey.r, 1e-20);
        grey = vec3(v * v);
    }
    if (uShadowTone != vec3(0.0) || uHighlightTone != vec3(0.0)) {
        float high = smoothstep(0.25, 0.8, sqrt(grey.r));
        vec3 tone = mix(uShadowTone, uHighlightTone, high);
        away += grey * (1.0 - grey) * tone;
        grade += length(tone);
    }
    vec3 share = max(away / max(1.0 - grey, 1e-6), -away / max(grey, 1e-6));
    c = clamp(grey + away * easing(gamutShare(share, grade)), 0.0, 1.0);

    // The background is behind the light: all of it where there is none, nothing of it in white.
    c += uBackground * (1.0 - c);

    c = mix(1.055 * pow(max(c, 1e-9), vec3(1.0 / 2.4)) - 0.055, 12.92 * c, lessThanEqual(c, vec3(0.0031308))); // sRGB
    c *= uOpacity;

    // Dither by under one 8-bit step, so that smooth dark gradients do not band when quantised.
    // The pattern is fixed per pixel: no flicker between frames, and identical input gives
    // identical output. Triangular; exact black and white are left alone.
    vec2 px = gl_FragCoord.xy;
    float n1 = fract(52.9829189 * fract(dot(px, vec2(0.06711056, 0.00583715))));
    float n2 = fract(52.9829189 * fract(dot(px + 5.588238, vec2(0.06711056, 0.00583715))));
    c += (n1 + n2 - 1.0) / 255.0 * step(1e-5, c) * step(c, vec3(1.0 - 1e-5));
    FragColor = vec4(c, 1.0);
}
