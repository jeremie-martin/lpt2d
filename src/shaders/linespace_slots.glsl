// The three fixed-point counters of a slot. Each orientation has one buffer:
// three planes of n words each, then four bits per slot. The first plane
// gets every deposit. The others only count carries. See docs/LINE_SPACE.md.
layout(std430, binding = 10) buffer Slots0 { uint slots0[]; };
layout(std430, binding = 9) buffer Slots1 { uint slots1[]; };
layout(std430, binding = 11) buffer Stats {
    uint wrapped;
    uint segment_count; // used only in the counting shader
    uint put_count, put_carries;
};

uint add_word(int o, uint i, uint value) {
    return o == 0 ? atomicAdd(slots0[i], value) : atomicAdd(slots1[i], value);
}

uvec3 digits(uint word) {
    return uvec3(word & 1023u, (word >> 10u) & 2047u, word >> 21u);
}

// Split the input before adding so even the largest uint is safe.
uint carries(uint digit, uint units, uint incoming, uint bits) {
    uint mask = (1u << bits) - 1u;
    return (units >> bits) + ((digit + (units & mask) + incoming) >> bits);
}

void add_units(int o, uint slot, uint n, uvec3 units) {
    if (units == uvec3(0u))
        return;

    // One addition to a word of 10, 11 and 11 bits. If any digit carries,
    // the first one to do so ends up smaller than its input.
    uint delta = units.x + (units.y << 10u) + (units.z << 21u);
    uint old = add_word(o, slot, delta);
    if (all(greaterThanEqual(digits(old + delta), units)))
        return;

    uvec3 before = digits(old);
    uint x = carries(before.x, units.x, 0u, 10u);
    uint y = carries(before.y, units.y, x, 11u);
    uint z = carries(before.z, units.z, y, 11u);

    // The carry counts have 22 bits apiece. Mark the slot for gather and
    // clearing. Two bits next to the mark hold the top of the Z count.
    uint tag = 3u * n + slot / 8u, shift = 4u * (slot % 8u);
    if (o == 0)
        atomicOr(slots0[tag], 4u << shift);
    else
        atomicOr(slots1[tag], 4u << shift);

    // A word wrapping carries into the next word. A count overflowing
    // its own field means the slot overflowed, whatever the other counts.
    uint xy = x + (y << 22u);
    uint a = add_word(o, n + slot, xy);
    if ((a & 0x3fffffu) + x >= (1u << 22u))
        atomicOr(wrapped, 1u);

    y = (y >> 10u) + uint(a + xy < a);
    if ((y | z) == 0u)
        return;
    uint yz = y + (z << 12u);
    uint b = add_word(o, 2u * n + slot, yz);
    if ((b & 4095u) + y >= 4096u)
        atomicOr(wrapped, 1u);

    z = (z >> 20u) + uint(b + yz < b);
    if (z != 0u) {
        uint c = add_word(o, tag, z << shift);
        if (((c >> shift) & 3u) + z >= 4u)
            atomicOr(wrapped, 1u);
    }
}

// Gather binds the current orientation at 10.
uvec3 slot_total(uint slot, uint n) {
    uvec3 fine = digits(slots0[slot]);
    uint tag = slots0[3u * n + slot / 8u] >> (4u * (slot % 8u));
    if ((tag & 4u) == 0u)
        return fine;

    uint a = slots0[n + slot], b = slots0[2u * n + slot];
    uvec3 high = uvec3(a & 0x3fffffu, (a >> 22u) | ((b & 4095u) << 10u),
                       (b >> 12u) | ((tag & 3u) << 20u));
    const uvec3 bits = uvec3(10, 11, 11);
    uvec3 sum = (high << bits) | fine;
    // The packed adds also added X's carries to Y and Y's to Z. A bit
    // beyond the 32nd is valid exactly when subtracting them borrows it back.
    uvec3 extra = uvec3(0u, high.x, high.y);
    if (any(notEqual(high >> (32u - bits), uvec3(lessThan(sum, extra)))))
        atomicOr(wrapped, 1u);
    return sum - extra;
}
