#version 430 core
// The display stage: from the light of a pixel to its 8-bit colour. `Look` (scene.h) says what
// each number is for; tests/_render.py has the same steps in NumPy, which the tests hold this to.
//
// The same program also draws what glow.frag spreads (uExcess): what is brighter than white.

in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D uLight;    // accumulated light in white-normalised XYZ, top row first
uniform mat3 uToLight;       // from that to light as RenderSession::read_light() gives it
uniform sampler2D uBodies;   // what the insides of bodies that glow add to that, in the same colours
uniform bool uAnyGlows;      // whether there are any
uniform sampler2D uFill;     // the fills, in colours the display can show
uniform vec3 uExposure;      // 2^stops including white balance
uniform vec2 uZones;         // shadow and highlight stops
uniform vec2 uGrade;         // largest handle displacement in quarters, strength of white balance
uniform vec4 uCurve[4];      // Bezier controls for each quarter, in sqrt luminance
uniform vec3 uShadowTone, uHighlightTone; // zero-luminance colour offsets
uniform float uDepth;
uniform float uColor;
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
// with zero initial slope. Fade the rounding out with the grade itself.
float gamutShare(vec3 share, float grade) {
    float hi = max(share.r, max(share.g, share.b));
    if (grade == 0.0) return hi;
    float lo = min(share.r, min(share.g, share.b));
    float mid = max(min(share.r, share.g), min(max(share.r, share.g), share.b));
    float w = 0.4 * smoothstep(0.0, 0.4, grade);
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
    vec3 c = (intoGamut(light) + texture(uFill, at).rgb) * uExposure;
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

    // Strong light is driven on to white, as on film: orange goes through yellow.
    float stops = log2(max(dot(c, LUMINANCE), 1e-6)) - log2(uWhite);
    c *= exp2(2.5 * smoothstep(0.0, 1.0, stops / uWhiteSoftness + 0.4));

    // Dim light sinks, by its share of itself and the depth: it is never cut to zero.
    c *= c / (c + max(uDepth, 1e-5));
    c = 0.18 * pow(c / 0.18, vec3(1.05));

    // One curve per channel, which reaches white near uWhite: y / (1 + y^8)^(1/8), written for
    // y > 1 so that y^8 cannot overflow.
    vec3 y = c * (1.0 + c / uWhite / uWhite) / (1.0 + c);
    vec3 under = min(y, 1.0), over = 1.0 / max(y, 1.0);
    c = mix(under / pow(1.0 + pow(under, vec3(8.0)), vec3(0.125)), 1.0 / pow(1.0 + pow(over, vec3(8.0)), vec3(0.125)),
            greaterThan(y, vec3(1.0)));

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
