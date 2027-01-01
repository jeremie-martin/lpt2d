#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ears {

// A pilot is separate from the rays in a rendered frame. The counts
// describe decisions on the pilot paths, before any branches are drawn.
struct Stats {
    int pilot_rays = 0;
    int decisions = 0;
    int splits = 0;          // sites at which branching was selected
    double terminated = 0;  // expected number of roulette terminations
    // Estimated cost and residual variance, summed over the pilot paths.
    // Only their product on the same pilot is used to compare policies.
    double work = 0, variance = 0;
    double score() const { return work * variance; }
};

// One per edge, in path order, with exactly 'depth' slots per path.
// Layout shared with ears.glsl (std430).
struct Step {
    float moment;        // integral of squared colour over the visible length
    float pixels;        // negative outside the view, zero in unused slots
    uint32_t footprint;  // three 10-bit indices in a low-resolution image
    uint32_t cell;       // class of the interaction at the end of the edge
    float power;         // incident power, zero if no decision is possible
    float same;          // probability of repeating the same scattering event
};
static_assert(sizeof(Step) == 24);

constexpr int kPilotRays = 1024;
constexpr int kCells = 2 * 3 * 8 * 8;
constexpr int kChildren = 8;
constexpr float kMinReach = 1.0f / 256.0f;

// Weighted uses the ordinary dim-path roulette. Full keeps all primary
// continuations, exactly as observed by the pilot.
enum class Mode { Weighted, Full, Roulette, Split };

struct Policy {
    // At a hit, multiply by incident power to get the roulette and splitting factors.
    std::array<std::array<float, 2>, kCells> rates{};
    Stats stats;
    Mode mode = Mode::Full;
    int records = 0; // batching hint, independent of the continuation method

    void validate() const;
};

// The GPU writes fixed-length rows. Retain just the occupied prefixes,
// in primary order, across any number of readbacks.
class Pilot {
public:
    void append(std::span<const Step> batch, int depth);
    Policy fit(bool allow_splitting) const;
    // Score given rates on the same observations. Only the tests of the model use it.
    Policy evaluate(Policy policy) const;

private:
    std::vector<Step> steps_;
    std::vector<size_t> offsets_{0};
};

} // namespace ears
