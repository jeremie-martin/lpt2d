// Shared by the tracer (how many cuts) and deposit (what to put in
// each interval). The slowest fading channel sets the integration
// variable u = exp(-beta*t), so every channel's density peaks at u = 1.
vec3 packet_peak(vec3 c0, vec3 c1, vec3 tau, out float beta) {
    vec3 loss = max(c0 - c1, vec3(0.0));
    vec3 rates = mix(vec3(1e30), tau, greaterThan(loss, vec3(0.0)));
    beta = loss == vec3(0.0) ? 0.0 : min(rates.x, min(rates.y, rates.z));
    if (!(beta > 0.0)) return vec3(0.0);
    // Use the limit of tau/(1-exp(-tau)) where subtraction loses precision.
    vec3 density = mix(tau / (1.0 - exp(-tau)), 1.0 + 0.5 * tau, lessThan(tau, vec3(0.001)));
    return loss * (density / beta);
}

// Balance squared error proportional to |peak|² / n² against work
// linear in n. Six strata at unit white, at most 37 for a bright packet.
// The count fits above the 24 random bits of the offset. Counts 1..37
// always encode finite normal floats in the existing packet layout.
float packet_grid(vec3 c0, vec3 c1, vec3 tau, uint bits) {
    float beta;
    vec3 peak = packet_peak(c0, c1, tau, beta);
    float variation = dot(peak, peak) / 3.0;
    float count = ceil(6.0 * pow(clamp(variation, 0.0, 225.0), 1.0 / 3.0));
    return uintBitsToFloat((max(1u, uint(count)) << 24u) | (bits >> 8u));
}
