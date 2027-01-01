// Geometry and media for trace.comp. search() reports the nearest hit
// and leaves the incident medium in medium_now. medium_beyond() consumes
// the same crossing mask to find the medium on the other side.

// ── Scene ───────────────────────────────────────────────────────────────

// `medium` in each primitive: the material of its surface in the low 15 bits, then whether it
// bounds a medium, and in the high 16 the region it bounds.
struct GPUCircle {
    vec2 center;
    float radius;
    uint medium; // material, whether it bounds a medium, and the region: see material_of
};

struct GPUSeg {
    vec2 a;
    vec2 b;
    uint medium;
    float _pad;
};

// An arc of a conic: the rational quadratic Bezier curve with weight w on p1.
struct GPUConic {
    vec2 p0;
    vec2 p1;
    vec2 p2;
    float w;
    uint medium;
};

struct GPUEllipse {
    vec2 center;
    float inv_a2, inv_b2;
    float rot_cos, rot_sin;
    uint medium;
    float _pad;
};

// Consecutive pieces, all straight or all curved, and a circle around them: a ray that
// passes it by crosses none of them. Those of short outlines have an endless circle.
struct GPURun {
    vec2 center;
    float radius;
    uint pieces; // how many in the low 8 bits, the first in those above
};

struct GPUMaterial {
    float cauchy_a, roughness, metallic, transmission; // the index is cauchy_a + cauchy_b / nm^2 ...
    float absorption, cauchy_b, albedo;
    uint between; // not 0: a surface that goes from one to another along a piece, whose indices these are (low 16 bits, high 16)
    // Where `between` is not 0: which part of the way between the two the piece is, from and to,
    // and the share of its length before the vertex. See second_share.
    float spectral_c0, spectral_c1, spectral_c2;
    float spectral; // 1 when anything about it depends on wavelength
    // ... or, with the first b not 0, the Sellmeier formula of a real glass, c in um^2
    float sellmeier_b0, sellmeier_b1, sellmeier_b2, sellmeier_c0, sellmeier_c1, sellmeier_c2;
};

struct GPULight {
    uint type;    // 0 = point, 1 = segment, 2 = projector, 3 = the surface of a primitive, 4 = the sky, 5 = neon arc
    uint around; // projector: rays start around a circle of its radius, not along its aperture; type 3: the surface that shines
    float level; // what its spectrum is multiplied by: for a black body, what brings its mean to 1
    float softness;
    vec2 pos_a; // type 3: how much of the primitive's surface it is at the primitive's two ends
    vec2 pos_b; // type 3: the layer of a contact that shines, or -1
    vec2 dir;
    float spread; // projector half-angle
    float source_radius;
    float wavelength_min;
    float wavelength_max;
    uint spectrum_type; // 0 = range, 1 = colour, 2 = black body at spectral_c0 kelvin, 3 = lines
    float spectral_c0, spectral_c1, spectral_c2;
    float whole_x, whole_y, whole_z; // colour of the light's whole spectrum
    int from;                        // type 3: the primitive that shines
    int interior;                    // type 3: +1 if the shape's inside is on the normal's side, -1 the other, 0 none
    float length;                    // type 3: its length
    uint lines_first, lines_count;   // a spectrum of lines: which of spectral_lines are its own
};

// A region a ray can be inside: a word like those of its boundary primitives, but with the
// material that fills it. After the regions come the layers of the contacts (see "Contacts" in trace.comp).
struct GPURegion {
    uint medium;
    uint layer; // of a layer: 1 for the last of its contact, 2 if its body is on the side of the primitive's normal, 4 if on the other
};

layout(std430, binding = 0) readonly buffer CircleBuf { GPUCircle circles[]; };
layout(std430, binding = 1) readonly buffer SegmentBuf { GPUSeg segments[]; };
layout(std430, binding = 2) readonly buffer LightBuf { GPULight lights[]; };
struct Share {
    uint last; // inclusive, so the final endpoint fits in a uint
    float weight; // physical fraction / actual sampling probability
};
layout(std430, binding = 5) readonly buffer ShareBuf { Share light_shares[]; };
layout(std430, binding = 6) readonly buffer ConicBuf { GPUConic conics[]; };
layout(std430, binding = 7) readonly buffer RegionBuf { GPURegion regions[]; };
layout(std430, binding = 8) readonly buffer EllipseBuf { GPUEllipse ellipses[]; };
#ifdef RAY_INDEX
layout(std430, binding = 10) readonly buffer IndexBuf {
    uint slopes, bins;
    vec2 centre;
    float binScale, nearLimit;
    uint indexWords[];
};

// The offsets count 16-bit primitive indices, two to each word.
uint candidate(uint j) {
    return (indexWords[j >> 1u] >> (16u * (j & 1u))) & 0xffffu;
}
#else
// The runs of segments, then those of conics.
layout(std430, binding = 10) readonly buffer RunBuf { GPURun runs[]; };
#endif
layout(std430, binding = 9) readonly buffer MaterialBuf { GPUMaterial materials[]; };
struct SpectralLine {
    float nm, sigma;
    Share share;
};
layout(std430, binding = 11) readonly buffer LineBuf { SpectralLine spectral_lines[]; };

uniform uint uNumCircles;
// The common packed layout has a single segment run and no ellipses.
// Circles and any following conic runs still use the same intersection code.
#ifdef SINGLE_SEGMENT_RUN
const uint uNumSegmentRuns = 1u;
#else
uniform uint uNumSegmentRuns;
#endif
#ifdef NO_ELLIPSES
const uint uNumEllipses = 0u;
#else
uniform uint uNumEllipses;
#endif
#ifdef NO_CONICS
const uint uNumRuns = 1u;
#else
uniform uint uNumRuns;
#endif
uniform uint uNumRegions;
uniform uint uNumLights;

const int NO_PRIM = -1;
// Primitive numbers: the kind in the top bits, the index within its buffer below.
const int CIRCLE = 0, SEGMENT = 1 << 28, CONIC = 2 << 28, ELLIPSE = 3 << 28;

// ── Intersection ────────────────────────────────────────────────────────

struct Hit {
    float t;
    vec2 point; // on the primitive itself, not as far along the ray as t says
    vec2 normal;
    uint medium; // material and region of the primitive
    int prim;
    float u; // where along a piece of an outline
};

// A search notes every crossing ahead of the ray, not only the nearest: a
// region whose boundary is crossed an odd number of times is one the ray is
// inside as it sets out. One bit a region.
const uint CONTACT = 1024u; // a primitive with a region from here on is a contact, and this many less its first layer
// Up to 32 regions, the entire set fits in one register. For larger
// scenes each bit of the mask identifies a nonempty word. A clear bit
// means zero regardless of what a previous search left in that word.
uint region_mask;
#ifndef SINGLE_REGION_WORD
uint region_words[32]; // up to 1024 regions
#endif

void toggle_region(uint region) {
#ifdef SINGLE_REGION_WORD
    region_mask ^= 1u << region;
#else
    uint word = region >> 5, bit = 1u << word;
    uint previous = (region_mask & bit) != 0u ? region_words[word] : 0u;
    uint current = previous ^ (1u << (region & 31u));
    region_words[word] = current;
    region_mask = current == 0u ? region_mask & ~bit : region_mask | bit;
#endif
}

void crossed(uint medium) {
    if ((medium & 0x8000u) != 0u) {
        uint region = medium >> 16;
        if (SURFACES && region >= CONTACT) {
            for (uint i = uNumRegions + (region - CONTACT);; i++) {
                uint word = regions[i].medium;
                if ((word & 0x8000u) != 0u)
                    toggle_region(word >> 16);
                if ((regions[i].layer & 1u) != 0u)
                    return;
            }
        }
        toggle_region(region);
    }
}

// Where the ray oc + t * rd meets the circle of radius r about the origin:
// the nearer t in x, the farther in y. False if it misses.
//
// The textbook discriminant b^2 - (|oc|^2 - r^2) subtracts two numbers the
// size of the squared distance to the circle, and loses the hit point's
// accuracy when the ray starts far away. The distance from the centre to the
// ray's line is found directly instead, and the root that would be the
// difference of two nearly equal numbers comes from the product of the roots.
bool circle_roots(vec2 oc, vec2 rd, float r, out vec2 t) {
    float b = dot(oc, rd);
    vec2 off = oc - b * rd; // from the centre to the nearest point of the line
    float disc = r * r - dot(off, off);
    if (disc < 0.0)
        return false;
    float q = -(b + (b < 0.0 ? -1.0 : 1.0) * sqrt(disc));
    float other = q != 0.0 ? (dot(oc, oc) - r * r) / q : q;
    t = vec2(min(q, other), max(q, other));
    return true;
}

// The same for a ray that starts on the circle: it meets the circle again
// only if it heads inwards, and then at the far root.
bool circle_far_root(vec2 oc, vec2 rd, float r, out float t) {
    float b = dot(oc, rd);
    if (b >= 0.0)
        return false;
    vec2 off = oc - b * rd;
    t = sqrt(max(r * r - dot(off, off), 0.0)) - b;
    return true;
}

void hit_circle(vec2 ro, vec2 rd, GPUCircle c, int prim, bool leaving, inout Hit best) {
    vec2 oc = ro - c.center, roots;
    if (leaving) {
        if (!circle_far_root(oc, rd, c.radius, roots.y))
            return;
        roots.x = -1.0;
    } else if (!circle_roots(oc, rd, c.radius, roots)) {
        return;
    }
    if (roots.y <= 0.0)
        return;
    // Two forward crossings cancel. Flip the bit only when just the exit is ahead.
    if (roots.x <= 0.0)
        crossed(c.medium);
    float t = roots.x > 0.0 ? roots.x : roots.y;
    if (t >= best.t)
        return;
    vec2 n = normalize(oc + rd * t);
    best = Hit(t, c.center + c.radius * n, n, c.medium, prim, 0.0);
}

// ── Outlines ──
//
// Whether a ray's line crosses a piece is decided by the sides of the line
// its end points lie on, a point on the line counting as on the left. The
// piece that shares an end point computes the same number for it, so of two
// pieces that meet, exactly one is crossed there.
//
// A ray that has just left a piece starts on it, and rounding can put its
// origin on either side of the next piece when the two are close. So for the
// ends of the piece it left, nothing is taken from where the origin fell:
//   - which side of the ray's line each end lies on follows from the ray
//     having crossed the piece between them;
//   - and where rounding leaves undecided whether the ray meets a neighbour
//     ahead of its origin or behind, it is ahead exactly when the ray heads
//     across that neighbour away from the side the piece it left lies on.

const float ROUNDING = 1.0 / 1048576.0; // sixteen units in the last place of a float

float cross2(vec2 a, vec2 b) { return a.x * b.y - a.y * b.x; }

// How far the point p lies to the left of the ray's line, times |rd|.
float beside(vec2 ro, vec2 rd, vec2 p) { return cross2(rd, p - ro); }

// The ends of the piece the ray has left: where they are, the side of the
// ray's line each lies on, and the direction of the piece away from each.
// Name both ends so the shader can keep their fields in registers.
struct Endpoint {
    vec2 at;
    float side;
    vec2 into;
};
Endpoint first_end, last_end;
bool has_ends;

// For a curved piece: where the ray's line crosses it the other time, and
// whether that is ahead of the ray.
float other_u;
bool other_ahead;

vec3 conic_weights(float w, float u) {
    float v = 1.0 - u;
    return vec3(v * v, 2.0 * w * u * v, u * u);
}

vec2 conic_tangent(GPUConic k, float u) {
    float v = 1.0 - u;
    return k.w * v * v * (k.p1 - k.p0) + u * v * (k.p2 - k.p0) + k.w * u * u * (k.p2 - k.p1);
}

void leave(vec2 ro, vec2 rd, int from, float from_u) {
    has_ends = false;
    int index = from & 0x0fffffff;
    int kind = from - index;
    if (kind == SEGMENT) {
        GPUSeg s = segments[index];
        vec2 d = s.b - s.a;
        float side = cross2(rd, d) < 0.0 ? -1.0 : 1.0;
        first_end = Endpoint(s.a, -side, d);
        last_end = Endpoint(s.b, side, -d);
        has_ends = true;
    } else if (kind == CONIC) {
        GPUConic k = conics[index];
        // The distance beside the line is qa (u - from_u) (u - other_u) along the piece.
        float a = beside(ro, rd, k.p0), b = k.w * beside(ro, rd, k.p1), c = beside(ro, rd, k.p2);
        float qa = a - 2.0 * b + c, h = b - a;
        bool curved = qa != 0.0;
        other_u = curved ? -2.0 * h / qa - from_u : 2.0;
        float lead = curved ? (qa < 0.0 ? -1.0 : 1.0) : (h < 0.0 ? 1.0 : -1.0);
        first_end = Endpoint(k.p0, lead * (curved && other_u < 0.0 ? -1.0 : 1.0), k.p1 - k.p0);
        last_end = Endpoint(k.p2, curved ? lead * (other_u > 1.0 ? -1.0 : 1.0) : -lead, k.p1 - k.p2);
        has_ends = true;
        // A conic is met again by a ray that heads into its hollow side.
        other_ahead = (cross2(conic_tangent(k, from_u), rd) < 0.0) == (cross2(k.p1 - k.p0, k.p2 - k.p0) < 0.0);
    }
}

// `beside` for an end point of a piece, and which end of the piece the ray left it is, if any.
float beside_end(vec2 ro, vec2 rd, vec2 p, out int joint) {
    float s = beside(ro, rd, p);
    joint = -1;
    if (!has_ends)
        return s;
    if (p == first_end.at) {
        joint = 0;
        return first_end.side * max(abs(s), 1e-30);
    }
    if (p == last_end.at) {
        joint = 1;
        return last_end.side * max(abs(s), 1e-30);
    }
    return s;
}

// Whether a crossing at `point`, t along the ray, is ahead of it. `joint`
// is the end of the piece the ray left that this piece starts from, if any,
// and `into` the direction of this piece away from it.
bool ahead(vec2 ro, vec2 rd, vec2 point, inout float t, int joint, vec2 into) {
    float undecided = ROUNDING * (abs(ro.x) + abs(ro.y) + abs(point.x) + abs(point.y));
    if (joint < 0 || abs(t) > undecided)
        return t > 0.0;
    t = max(t, 0.0);
    vec2 other = joint == 0 ? first_end.into : last_end.into;
    return (cross2(into, rd) < 0.0) != (cross2(into, other) < 0.0);
}

void hit_segment(vec2 ro, vec2 rd, GPUSeg s, int prim, inout Hit best) {
    int joint_a, joint_b;
    float sa = beside_end(ro, rd, s.a, joint_a), sb = beside_end(ro, rd, s.b, joint_b);
    if ((sa < 0.0) == (sb < 0.0))
        return;
    vec2 d = s.b - s.a;
    float u = sa / (sa - sb);
    vec2 point = s.a + d * u;
    float t = dot(point - ro, rd);
    bool near_a = joint_a >= 0 && (joint_b < 0 || u < 0.5);
    if (!ahead(ro, rd, point, t, near_a ? joint_a : joint_b, near_a ? d : -d))
        return;
    crossed(s.medium);
    if (t >= best.t)
        return;
    best = Hit(t, point, normalize(vec2(-d.y, d.x)), s.medium, prim, u);
}

// Along a conic arc the distance to the left of the ray's line is
//   (a (1-u)^2 + 2 b u (1-u) + c u^2) / (a positive number),
// with a and c the distances of its ends and b that of p1 times the weight.
// As for a straight piece, it is crossed once when its ends lie on different
// sides. When they lie on the same side it is crossed twice or not at all,
// and twice exactly when p1 pulls it far enough across: b on the other side
// and b^2 > a c. Where the crossings are is then computed, but whether they
// exist is not left to that computation.
void hit_conic(vec2 ro, vec2 rd, GPUConic k, int prim, bool leaving, inout Hit best) {
    vec2 u;
    bvec2 met;
    int joint_0 = -1, joint_2 = -1;
    if (leaving) {
        u = vec2(other_u);
        // `leave` puts an end the line passes exactly through on the side that has the
        // line cross the piece before it, so the piece is met there: 0 and 1 included.
        met = bvec2(other_ahead && other_u >= 0.0 && other_u <= 1.0, false);
    } else {
        float a = beside_end(ro, rd, k.p0, joint_0), b = k.w * beside(ro, rd, k.p1),
              c = beside_end(ro, rd, k.p2, joint_2);
        bool once = (a < 0.0) != (c < 0.0);
        float disc = b * b - a * c;
        if (!once && !((a < 0.0 ? b > 0.0 : b < 0.0) && disc > 0.0))
            return;
        // The two roots in u of (a - 2b + c) u^2 + 2 (b - a) u + a, the stable way.
        float qa = a - 2.0 * b + c, h = b - a;
        float q = -(h + (h < 0.0 ? -1.0 : 1.0) * sqrt(max(disc, 0.0)));
        u = vec2(qa != 0.0 ? q / qa : 2.0, q != 0.0 ? a / q : 2.0);
        // Crossed once, it is at the root deeper inside the arc.
        vec2 depth = min(u, 1.0 - u);
        met = once ? bvec2(depth.x >= depth.y, depth.x < depth.y) : bvec2(true);
        u = clamp(u, 0.0, 1.0);
    }
    for (int i = 0; i < 2; i++) {
        if (!met[i])
            continue;
        vec3 weights = conic_weights(k.w, u[i]);
        vec2 point = (k.p0 * weights.x + k.p1 * weights.y + k.p2 * weights.z) / (weights.x + weights.y + weights.z);
        float t = dot(point - ro, rd);
        if (leaving) {
            t = max(t, 0.0);
        } else {
            bool near_0 = joint_0 >= 0 && (joint_2 < 0 || u[i] < 0.5);
            if (!ahead(ro, rd, point, t, near_0 ? joint_0 : joint_2, near_0 ? k.p1 - k.p0 : k.p1 - k.p2))
                continue;
        }
        crossed(k.medium);
        if (t >= best.t)
            continue;
        vec2 tangent = conic_tangent(k, u[i]);
        best = Hit(t, point, normalize(vec2(-tangent.y, tangent.x)), k.medium, prim, u[i]);
    }
}

// An ellipse is a unit circle in coordinates turned to its axes and divided by them.
void hit_ellipse(vec2 ro, vec2 rd, GPUEllipse e, int prim, bool leaving, inout Hit best) {
    float cr = e.rot_cos, sr = e.rot_sin;
    vec2 oc = ro - e.center;
    vec2 inv = sqrt(vec2(e.inv_a2, e.inv_b2));
    vec2 lo = vec2(oc.x * cr + oc.y * sr, -oc.x * sr + oc.y * cr) * inv;
    vec2 ld = vec2(rd.x * cr + rd.y * sr, -rd.x * sr + rd.y * cr) * inv;
    float stretch = length(ld);
    ld /= stretch;
    vec2 roots;
    if (leaving) {
        if (!circle_far_root(lo, ld, 1.0, roots.y))
            return;
        roots.x = -1.0;
    } else if (!circle_roots(lo, ld, 1.0, roots)) {
        return;
    }
    if (roots.y <= 0.0)
        return;
    if (roots.x <= 0.0) // as for a circle
        crossed(e.medium);
    float t = roots.x > 0.0 ? roots.x : roots.y;
    if (t / stretch >= best.t)
        return;
    vec2 on = normalize(lo + ld * t); // on the unit circle
    vec2 lp = on / inv, ln = normalize(on * inv);
    best = Hit(t / stretch, e.center + vec2(lp.x * cr - lp.y * sr, lp.x * sr + lp.y * cr),
               vec2(ln.x * cr - ln.y * sr, ln.x * sr + ln.y * cr), e.medium, prim, 0.0);
}

// Whether a ray may cross a piece of a run. What rounding can make of the pieces' own
// tests is allowed for, so that leaving out the others changes nothing.
bool may_cross(vec2 ro, vec2 rd, GPURun run) {
    vec2 to = run.center - ro;
    float reach = run.radius + ROUNDING * (abs(ro.x) + abs(ro.y) + abs(run.center.x) + abs(run.center.y));
    return abs(cross2(rd, to)) <= reach && dot(rd, to) >= -reach;
}

// Nearest hit of a ray that has just left primitive `from` (NO_PRIM for a
// ray from a light).
Hit hit_scene(vec2 ro, vec2 rd, int from, float from_u) {
    leave(ro, rd, from, from_u);
    Hit best = Hit(1e30, vec2(0.0), vec2(0.0), 0u, NO_PRIM, 0.0);
#ifdef RAY_INDEX
    vec2 p = ro - centre;
    uint cell = 2u * slopes * bins;
    // At great distances cancellation in the intercept can exceed the
    // padding of the index. Use its exhaustive list for those origins.
    if (max(abs(p.x), abs(p.y)) <= nearLimit) {
        bool steep = abs(rd.x) < abs(rd.y);
        float m = steep ? rd.x / rd.y : rd.y / rd.x;
        float b = steep ? p.x - m * p.y : p.y - m * p.x;
        uint row = min(uint((m + 1.0) * (0.5 * float(slopes))), slopes - 1u);
        uint column = uint(clamp(b * binScale + 0.5 * float(bins), 0.0, float(bins - 1u)));
        cell = (row + (steep ? slopes : 0u)) * bins + column;
    }
    uint base = cell * 4u; // four starts, the next cell starts where this one ends
    for (uint j = indexWords[base + 0u]; j < indexWords[base + 1u]; ++j) {
        uint i = candidate(j);
        hit_circle(ro, rd, circles[i], CIRCLE + int(i), from == CIRCLE + int(i), best);
    }
    for (uint j = indexWords[base + 1u]; j < indexWords[base + 2u]; ++j) {
        uint i = candidate(j);
        if (from != SEGMENT + int(i)) hit_segment(ro, rd, segments[i], SEGMENT + int(i), best);
    }
    for (uint j = indexWords[base + 2u]; j < indexWords[base + 3u]; ++j) {
        uint i = candidate(j);
        hit_conic(ro, rd, conics[i], CONIC + int(i), from == CONIC + int(i), best);
    }
    for (uint j = indexWords[base + 3u]; j < indexWords[base + 4u]; ++j) {
        uint i = candidate(j);
        hit_ellipse(ro, rd, ellipses[i], ELLIPSE + int(i), from == ELLIPSE + int(i), best);
    }
#else
    for (uint i = 0u; i < uNumCircles; i++)
        hit_circle(ro, rd, circles[i], CIRCLE + int(i), from == CIRCLE + int(i), best);
    for (uint r = 0u; r < uNumSegmentRuns; r++) {
        if (!may_cross(ro, rd, runs[r]))
            continue;
        uint first = runs[r].pieces >> 8;
        for (uint i = first; i < first + (runs[r].pieces & 0xffu); i++)
            if (from != SEGMENT + int(i))
                hit_segment(ro, rd, segments[i], SEGMENT + int(i), best);
    }
    for (uint r = uNumSegmentRuns; r < uNumRuns; r++) {
        if (!may_cross(ro, rd, runs[r]))
            continue;
        uint first = runs[r].pieces >> 8;
        for (uint i = first; i < first + (runs[r].pieces & 0xffu); i++)
            hit_conic(ro, rd, conics[i], CONIC + int(i), from == CONIC + int(i), best);
    }
    for (uint i = 0u; i < uNumEllipses; i++)
        hit_ellipse(ro, rd, ellipses[i], ELLIPSE + int(i), from == ELLIPSE + int(i), best);
#endif
    return best;
}

// ── Curvature ───────────────────────────────────────────────────────────

// How fast the normal n of the surface turns along it at a hit: positive
// where the surface bulges towards the side n points to, 1 / radius on a
// circle.
float bend_of(Hit h, vec2 n) {
    int index = h.prim & 0x0fffffff;
    int kind = h.prim - index;
    float outward = dot(n, h.normal) < 0.0 ? -1.0 : 1.0;
    if (kind == CIRCLE)
        return outward / circles[index].radius;
    if (kind == CONIC) {
        // Of the curve C = A / W, whose velocity is 2 T / W^2 with T the tangent above:
        // cross(C', C'') / |C'|^3, which turns left; h.normal is on the left.
        GPUConic k = conics[index];
        float u = h.u, v = 1.0 - u;
        vec2 tangent = conic_tangent(k, u);
        vec2 turning = -2.0 * k.w * v * (k.p1 - k.p0) + (v - u) * (k.p2 - k.p0) + 2.0 * k.w * u * (k.p2 - k.p1);
        float sum = v * v + 2.0 * k.w * u * v + u * u;
        float speed = length(tangent);
        return -outward * (tangent.x * turning.y - tangent.y * turning.x) * sum * sum / (2.0 * speed * speed * speed);
    }
    if (kind == ELLIPSE) {
        // Of x^2 / a^2 + y^2 / b^2 = 1 at (x, y), with g its gradient halved.
        GPUEllipse e = ellipses[index];
        vec2 d = h.point - e.center;
        vec2 g = vec2(d.x * e.rot_cos + d.y * e.rot_sin, -d.x * e.rot_sin + d.y * e.rot_cos) * vec2(e.inv_a2, e.inv_b2);
        float steep = length(g);
        return outward * (g.y * g.y * e.inv_a2 + g.x * g.x * e.inv_b2) / (steep * steep * steep);
    }
    return 0.0;
}

// ── Media ───────────────────────────────────────────────────────────────

// The regions the ray is inside, one bit each. The host numbers regions from
// the innermost out (smaller first, equal areas by optical properties),
// so the medium the ray is in, the smallest region
// around it, is the lowest bit set, however many there are.
//
// They are found again every time the ray sets out, from what lies ahead of
// it (`search`), and not kept from one piece of its path to the next by
// noting what it enters and leaves: a ray through the very point where two
// outlines cross meets one of them and, by rounding, has the other behind it
// already or still ahead, and a set kept up crossing by crossing would be
// wrong about that region for the rest of the path. As it is, such a ray is
// turned at that point by the one outline it met, as if the other were not
// there, and knows where it is again as it leaves.

// That region's word; -1 stands for empty space.
int medium_now;

// The word of a primitive or a region: the material in the low 15 bits, then whether
// crossing it changes the medium a ray is in, then the region it bounds.
uint material_of(uint medium) { return medium & 0x7fffu; }

float ior_at(int m, float nm) {
    if (m < 0)
        return 1.0;
    GPUMaterial mat = materials[material_of(uint(m))];
    if (!DISPERSION) return mat.cauchy_a;
    if (mat.sellmeier_b0 == 0.0)
        return mat.cauchy_a + mat.cauchy_b / (nm * nm);
    float um2 = nm * nm * 1e-6;
    return sqrt(1.0 + um2 * (mat.sellmeier_b0 / (um2 - mat.sellmeier_c0) + mat.sellmeier_b1 / (um2 - mat.sellmeier_c1) +
                             mat.sellmeier_b2 / (um2 - mat.sellmeier_c2)));
}

int innermost() {
    if (region_mask == 0u)
        return -1;
    int first = findLSB(region_mask);
#ifndef SINGLE_REGION_WORD
    first = first * 32 + findLSB(region_words[first]);
#endif
    return int(regions[first].medium);
}

// Crossing the boundary leaves each region the ray is inside and enters the others.
int medium_beyond(uint medium) {
    // This is the last use of the mask for this hit. The next search rebuilds it
    // even if the ray reflects. A contact toggles all its layers together.
    crossed(medium);
    return innermost();
}

// The nearest hit of a ray that has just left primitive `from`, and with it the regions the
// ray is inside on its way there.
Hit search(vec2 ro, vec2 rd, int from, float from_u) {
    region_mask = 0u;
    Hit h = hit_scene(ro, rd, from, from_u);
    medium_now = innermost();
    return h;
}
