// Choose the first of two masses and return the actual probability
// of the selected outcome. Count the smaller side on the integer grid:
// even one tick fits and a small tail never disappears in 1 - p.
bool choose_first(uint u, float a, float b, out float probability) {
    float small = min(a, b);
    uint ticks = small > 0.0 ? max(1u, uint(roundEven((small / (a + b)) * 4294967296.0))) : 0u;
    bool first_is_small = a <= b;
    bool rare = (first_is_small ? u : ~u) < ticks;
    float p = float(ticks) * (1.0 / 4294967296.0);
    probability = rare ? p : 1.0 - p;
    return rare == first_is_small;
}

// One of the four wavelengths at a dispersive interface. With 31
// bits even the final endpoint fits in uint. Give every positive
// weight at least one tick and assign the residual to the largest.
int choose_wavelength(uint u, vec4 weight, out float probability) {
    float total = weight.x + weight.y + weight.z + weight.w;
    float peak = max(max(weight.x, weight.y), max(weight.z, weight.w));
    int major = peak == weight.x ? 0 : peak == weight.y ? 1 : peak == weight.z ? 2 : 3;
    const uint size = 1u << 31u;
    uvec4 count = uvec4(roundEven((weight / total) * float(size)));
    count = max(count, uvec4(greaterThan(weight, vec4(0.0))));
    count[major] = 0u;
    count[major] = size - count.x - count.y - count.z - count.w;
    u >>= 1u;
    int j = u < count.x ? 0 : u < count.x + count.y ? 1 : u < count.x + count.y + count.z ? 2 : 3;
    probability = float(count[j]) * (1.0 / float(size));
    return j;
}
