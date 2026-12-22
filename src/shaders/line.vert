#version 430 core

// p0.xy, p1.xy, colour at p0, colour at p1 (see trace.comp)
struct LineSeg {
    float v[10];
};

layout(std430, binding = 3) readonly buffer OutputBuf { LineSeg segs[]; };

uniform vec2 uResolution;
uniform float uThickness;
uniform vec2 uBoundsMin;
uniform vec2 uViewScale;
uniform vec2 uViewOffset;

flat out vec3 vColor;    // at p0
flat out vec3 vLogFade;  // log of the colour ratio p1 / p0; zero when the segment does not fade
noperspective out float vAlong; // 0 at p0, 1 at p1
noperspective out float vLineDist;

vec2 world_to_pixel(vec2 w) {
    return (w - uBoundsMin) * uViewScale + uViewOffset;
}

void main() {
    uint seg_id = gl_InstanceID;
    LineSeg s = segs[seg_id];

    vec2 p0 = world_to_pixel(vec2(s.v[0], s.v[1]));
    vec2 p1 = world_to_pixel(vec2(s.v[2], s.v[3]));
    vec3 c0 = vec3(abs(s.v[4]), s.v[5], s.v[6]), c1 = vec3(s.v[7], s.v[8], s.v[9]); // sign of c0.x: see trace.comp
    vec2 dir = p1 - p0;
    float len = length(dir);
    if (!(len >= 0.001)) { gl_Position = vec4(0); return; }

    vec2 n = vec2(-dir.y, dir.x) / len * uThickness;

    // 6 vertices per quad: 0,1,2 = tri1; 3,4,5 = tri2
    vec2 pos;
    float dist;
    int vid = gl_VertexID;
    if      (vid == 0) { pos = p0 - n; dist = -1.0; }
    else if (vid == 1) { pos = p0 + n; dist =  1.0; }
    else if (vid == 2) { pos = p1 - n; dist = -1.0; }
    else if (vid == 3) { pos = p0 + n; dist =  1.0; }
    else if (vid == 4) { pos = p1 + n; dist =  1.0; }
    else               { pos = p1 - n; dist = -1.0; }

    vec2 ndc = (pos / uResolution) * 2.0 - 1.0;
    ndc.y = -ndc.y;
    gl_Position = vec4(ndc, 0.0, 1.0);
    vColor = c0;
    vLogFade = c0 == c1 ? vec3(0.0) : log(max(c1, vec3(1e-30)) / max(c0, vec3(1e-30)));
    vAlong = (vid == 2 || vid == 4 || vid == 5) ? 1.0 : 0.0;
    vLineDist = dist;
}
