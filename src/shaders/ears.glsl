// Prepended to trace.comp for EARS only. The pilot observes complete
// paths. The two production variants use a fixed table from that pilot.
#define EARS

uniform vec4 uEarsView; // centre and reciprocal size of the image rectangle

// Distinguish scattering from smooth transport. Outside the view it
// also matters whether the incident direction points back into it.
// Test the ray against the square on its axes and the ray's normal.
uint ears_cell(vec2 point, vec2 rd, bool scatter) {
    vec2 p = (point - uEarsView.xy) * uEarsView.zw;
    uint kind = scatter ? 3u : 0u;
    if (any(greaterThan(abs(p), vec2(0.5)))) {
        vec2 d = rd * uEarsView.zw;
        bool enters = all(lessThanEqual(sign(d) * p, vec2(0.5))) &&
                      abs(p.x * d.y - p.y * d.x) <= 0.5 * (abs(d.x) + abs(d.y));
        kind += enters ? 1u : 2u;
    }
    uvec2 at = uvec2(clamp((p + 0.5) * 8.0, vec2(0.0), vec2(7.0)));
    return (kind * 8u + at.y) * 8u + at.x;
}

#ifdef EARS_PILOT

// See ears::Step. Zero slots follow the last edge of each path.
struct Step {
    float moment, pixels;
    uint footprint, cell;
    float power, same;
};
layout(std430, binding = 3) buffer PilotBuf { Step steps[]; };
uniform float uPixels;
uint step_id;

uint pilot_pixel(vec2 point) {
    vec2 uv = (point - uEarsView.xy) * uEarsView.zw + 0.5;
    uvec2 p = uvec2(clamp(uv * vec2(32.0, 18.0), vec2(0.0), vec2(31.0, 17.0)));
    return p.y * 32u + p.x;
}

// Mean of exp(-d * t) over the edge, including the limit at d = 0.
vec4 transmission(vec4 d) {
    return mix((1.0 - exp(-d)) / max(d, vec4(0.001)), 1.0 - 0.5 * d, lessThan(d, vec4(0.001)));
}

void observe_piece(vec2 a, vec2 b, mat4x3 colour, vec4 start, float scale, vec4 tau) {
    float pixels = length(b - a) * uPixels;
    if (!(pixels > 0.0)) return;

    // Integrate squared colour along the clipped edge. A pair of
    // wavelengths contributes an exponential with their summed depth.
    vec3 ca = colour * start;
    float m = dot(ca, ca);
    if (tau != vec4(0.0)) {
        m = 0.0;
        for (int i = 0; i < 4; ++i)
            m += dot(colour[i] * start[i], colour * (start * transmission(tau + tau[i])));
    }
    steps[step_id].moment = m * (scale * scale) * pixels;
    steps[step_id].pixels = pixels;
    steps[step_id].footprint = pilot_pixel(mix(a, b, 1.0 / 6.0)) |
                               (pilot_pixel(mix(a, b, 0.5)) << 10u) |
                               (pilot_pixel(mix(a, b, 5.0 / 6.0)) << 20u);
}

#else
#define EARS_APPLY

uniform uint uLifetime[32]; // Sobol dimension 12
uniform float uMinReach;
uint lifetime_coordinate;
// Before a split the lifetime and its upper bound are integer ticks
// on the 24-bit sample grid. Up to eight copies fit exactly in a uint.
const float TICKS = 16777216.0;
uint lifetime;
float reach = 1.0;
float branch_weight = 1.0; // scale drawing only, never the material decisions

layout(std430, binding = 12) readonly buffer PolicyBuf { vec2 rates[]; };

#ifdef EARS_SPLIT
// The first three words are a DispatchIndirectCommand. In the replay
// dispatch, x selects a parent and y selects one of its extra children.
// The primary already drew child zero. No child branches again.
layout(std430, binding = 13) buffer BranchBuf {
    uint dispatch_x, dispatch_y, dispatch_z, extras, parents;
    uint families[];
};
uniform bool uReplay;
bool divided = false;
uint fade_seed;
uint rotation = 0u; // cyclic shift of future random coordinates

void split_lifetime(uint n, uint sibling) {
    uint width = uint(reach * TICKS);
    uint total = n * width;
    lifetime = n * lifetime + sibling * width;
    if (lifetime >= total) lifetime -= total;
    reach = float(total) / TICKS;
}

void enqueue(uint index, uint n) {
    uint id = atomicAdd(parents, 1u);
    uint count = n - 1u;
    families[id] = index * uint(EARS_CHILDREN) + count;
    if ((id & 63u) == 0u) atomicAdd(dispatch_x, 1u);
    if (count > 1u) atomicMax(dispatch_y, count);
    atomicAdd(extras, count);
}
#endif

// Conditional on having reached this hit, lifetime is uniform on
// [0, reach). Lowering reach to p retains p / reach of the paths.
// A split multiplies reach by the integer child count. The reciprocal
// of reach accounts for both operations, including roulette after a split.
bool continue_path(uint index, uint cell, float power, out uint shift) {
    shift = 0u;
    if (!(power > 0.0)) return false;
    vec2 target = power * rates[cell];
#ifdef EARS_SPLIT
    if (!divided && target.y > sqrt(2.0) * reach) {
        // Choose the same integer optimum as in ears.cpp.
        float n = target.y / reach;
        n = clamp(ceil(sqrt(n * n + 0.25) - 0.5), 2.0, float(EARS_CHILDREN));
        uint sibling = uReplay ? gl_WorkGroupID.y + 1u : 0u;
        if (uReplay) {
            // Shift by floor(2^32 * sibling / n) without overflowing
            // a uint. A two-child family always straddles the half mark.
            uint k = uint(n);
            shift = (0xffffffffu / k) * sibling + ((0xffffffffu % k + 1u) * sibling) / k;
        } else {
            enqueue(index, uint(n));
        }
        divided = true;
        // A random phase from the prefix, one stratum apart. If the
        // children all return to the old reach at the next hit, exactly
        // one survives. Each lifetime is still uniform on [0, reach).
        split_lifetime(uint(n), sibling);
    } else
#endif
    {
        float p = max(uMinReach, target.x);
        if (p < reach) {
            uint kept = uint(ceil(p * TICKS));
            if (lifetime >= kept) return false;
            reach = float(kept) / TICKS;
        }
    }
#ifdef EARS_SPLIT
    if (uReplay && !divided) return true; // the primary drew the common prefix
#endif
    branch_weight = 1.0 / reach;
    return true;
}
#endif
