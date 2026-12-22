#version 430 core
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D uFloatTexture; // accumulated light, white-normalised XYZ
uniform mat3 uToRGB;             // from that to linear sRGB
uniform sampler2D uFillTexture;
uniform float uMaxVal;
uniform float uExposureMult;
uniform float uContrast;
uniform float uInvGamma;
uniform int uToneMapOp;
uniform float uWhitePoint;
uniform float uAmbient;
uniform vec3 uBackground;
uniform float uOpacity;
uniform float uSaturation;
uniform float uVignette;
uniform float uVignetteRadius;
uniform vec2 uVignetteCenter;
uniform vec2 uVignetteInvSize;
uniform float uVignetteXScale;
uniform float uTemperature;
uniform float uHighlights;
uniform float uShadows;
uniform mat3 uHueRot;
uniform float uGrain;
uniform int uGrainSeed;
uniform float uChromaticAberration;

float toneMapReinhard(float v) { return v / (1.0 + v); }

float sanitizeRadiance(float v) {
    if (isnan(v) || v <= 0.0) return 0.0;
    if (isinf(v)) return 1.0e10;
    return min(v, 1.0e10);
}

vec3 sanitizeRadiance(vec3 v) {
    return vec3(sanitizeRadiance(v.r),
                sanitizeRadiance(v.g),
                sanitizeRadiance(v.b));
}

float toneMapReinhardExt(float v, float wp) {
    v = sanitizeRadiance(v);
    float w2 = max(wp * wp, 1.0e-12);
    if (v > 1.0) {
        // Algebraically equivalent to the usual expression, but avoids
        // v*v overflow for very bright mirror/caustic paths.
        return (1.0 + v / w2) / (1.0 + 1.0 / v);
    }
    return (v * (1.0 + v / w2)) / (1.0 + v);
}

float toneMapACES(float v) {
    v = sanitizeRadiance(v);
    float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((v * (a * v + b)) / (v * (c * v + d) + e), 0.0, 1.0);
}

float toneMapLog(float v, float wp) {
    v = sanitizeRadiance(v);
    return log(1.0 + v) / log(1.0 + max(wp, 1.0e-6));
}

float toneMap(float v, int op, float wp) {
    v = sanitizeRadiance(v);
    if (op == 1) return toneMapReinhard(v);
    if (op == 2) return toneMapReinhardExt(v, wp);
    if (op == 3) return toneMapACES(v);
    if (op == 4) return toneMapLog(v, wp);
    return clamp(v, 0.0, 1.0);
}

// Accumulated light at uv as linear sRGB. Saturated spectral colours lie
// outside the sRGB gamut and come out with a negative component; they are
// moved towards grey of the same luminance just far enough to be displayable.
vec3 sceneLight(vec2 uv) {
    vec3 rgb = uToRGB * texture(uFloatTexture, uv).rgb;
    float lum = max(dot(rgb, vec3(0.2126, 0.7152, 0.0722)), 0.0);
    float low = min(rgb.r, min(rgb.g, rgb.b));
    if (low < 0.0)
        rgb = lum + (rgb - lum) * (lum / (lum - low));
    return rgb;
}

void main() {
    vec2 flippedCoord = vec2(TexCoord.x, 1.0 - TexCoord.y);

    vec4 hdr;
    if (uChromaticAberration > 0.0) {
        // Away from the centre of the shot's frame, which is the image's unless it is seen from another camera.
        vec2 dir = flippedCoord - uVignetteCenter;
        hdr.r = sceneLight(flippedCoord + dir * uChromaticAberration).r;
        hdr.g = sceneLight(flippedCoord).g;
        hdr.b = sceneLight(flippedCoord - dir * uChromaticAberration).b;
        hdr.a = 1.0;
    } else {
        hdr = vec4(sceneLight(flippedCoord), 1.0);
    }

    vec3 color = sanitizeRadiance(hdr.rgb / uMaxVal * uExposureMult);

    // Add fill color (shape interiors) — sampled from a separate RGB16F texture
    vec3 fillColor = texture(uFillTexture, flippedCoord).rgb;
    color = sanitizeRadiance(color + fillColor);

    // Background replaces pixels with negligible light; threshold is in
    // post-exposure space so it works consistently across normalization modes.
    vec3 mask = step(vec3(1e-6), color);
    color = mix(uBackground, color + uAmbient, mask);

    // Highlights / shadows: luminance-weighted pre-tonemap lift
    if (uHighlights != 0.0 || uShadows != 0.0) {
        float lum = dot(color, vec3(0.2126, 0.7152, 0.0722));
        float sw = 1.0 - smoothstep(0.0, 0.5, lum);
        float hw = smoothstep(0.5, 1.0, lum);
        color += color * uShadows * sw + color * uHighlights * hw;
        color = max(color, vec3(0.0));
    }

    // Light brighter than the display's white loses its colour, as it does
    // on a sensor or on film: left alone, per-channel clipping turns a
    // saturated colour a few times brighter than white into a flat primary
    // or secondary (cyan, magenta, yellow fringes on bright dispersed beams).
    // The fade starts where the mean of the channels nears white and is
    // complete about four times above it; darker colours are untouched.
    float mean = (color.r + color.g + color.b) / 3.0;
    float over = smoothstep(0.15, 1.0, toneMap(0.25 * mean, uToneMapOp, uWhitePoint));
    color = mix(color, vec3(mean), over);

    // Tone mapping, per channel.
    for (int c = 0; c < 3; c++)
        color[c] = toneMap(color[c], uToneMapOp, uWhitePoint);
    color = clamp(sanitizeRadiance(color), 0.0, 1.0);

    // Contrast
    color = clamp((color - 0.5) * uContrast + 0.5, 0.0, 1.0);

    // Saturation in post-tonemap linear space (BT.709 luminance weights).
    // Integer approximation (218/732/74 >>10) used in renderer.cpp and stats.py.
    if (uSaturation != 1.0) {
        float lum = dot(color, vec3(0.2126, 0.7152, 0.0722));
        color = clamp(mix(vec3(lum), color, uSaturation), 0.0, 1.0);
    }

    if (uTemperature != 0.0)
        color *= vec3(1.0 + uTemperature * 0.3, 1.0, 1.0 - uTemperature * 0.3);

    // Hue rotation (precomputed on CPU; identity when hue_shift == 0)
    color = clamp(uHueRot * color, 0.0, 1.0);

    // Gamma
    color = pow(color, vec3(uInvGamma));

    // Film grain: hash-based noise in display space
    if (uGrain > 0.0) {
        vec2 seed = flippedCoord + vec2(float(uGrainSeed) * 0.7123, float(uGrainSeed) * 0.3217);
        float noise = fract(sin(dot(seed, vec2(12.9898, 78.233))) * 43758.5453) - 0.5;
        color = clamp(color + noise * uGrain, 0.0, 1.0);
    }

    // Vignette: radial edge darkening
    if (uVignette > 0.0) {
        vec2 uv = (flippedCoord - uVignetteCenter) * uVignetteInvSize;
        uv.x *= uVignetteXScale;
        float dist = length(uv) * 2.0;
        float vig = 1.0 - uVignette * smoothstep(uVignetteRadius, uVignetteRadius + 0.5, dist);
        color *= vig;
    }

    color *= uOpacity;

    // Dither by under one 8-bit step, so that smooth dark gradients do not
    // band when quantised. The pattern is fixed per pixel: no flicker between
    // frames, and identical input gives identical output.
    vec2 px = gl_FragCoord.xy;
    float n1 = fract(52.9829189 * fract(dot(px, vec2(0.06711056, 0.00583715))));
    float n2 = fract(52.9829189 * fract(dot(px + 5.588238, vec2(0.06711056, 0.00583715))));
    // Triangular, +-1 step; exact black and white are left alone.
    color += (n1 + n2 - 1.0) / 255.0 * step(1e-5, color) * step(color, vec3(1.0 - 1e-5));
    FragColor = vec4(color, 1.0);
}
