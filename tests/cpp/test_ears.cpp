// Decisions on small, exactly specified pilots, independent of the GPU.
#include "test_harness.h"
#include "ears.h"

#include <array>
#include <limits>
#include <stdexcept>

namespace {

ears::Policy train(std::span<const ears::Step> rows, int depth, bool split) {
    ears::Pilot pilot;
    pilot.append(rows, depth);
    return pilot.fit(split);
}

auto aperture(float same, float power) {
    // All rays pay for a first edge off screen. One in 16 hits the
    // reflector, in cell 1, and sends a second edge through the image.
    std::array<ears::Step, 2 * 256> pilot{};
    for (size_t i = 0; i < pilot.size(); i += 2) {
        pilot[i].pixels = -1;
        if (i % 32 != 0) continue;
        pilot[i].cell = 1;
        pilot[i].power = power;
        pilot[i].same = same;
        pilot[i + 1].pixels = 80;
        pilot[i + 1].moment = 80 * power * power;
    }
    return pilot;
}

} // namespace

TEST(ears_splits_scattered_but_not_identical_continuations) {
    const auto diffuse = aperture(0, 1);
    const auto fit = train(diffuse, 2, true);
    ASSERT_EQ(fit.stats.pilot_rays, 256);
    ASSERT_EQ(fit.stats.decisions, 16);
    ASSERT_EQ(fit.stats.splits, 16);
    ASSERT_EQ(fit.rates[0][1], 0);
    ASSERT_EQ(train(diffuse, 2, false).stats.splits, 0);
    ASSERT_EQ(train(aperture(1, 1), 2, true).stats.splits, 0);

    // Scaling every path changes the rates in inverse proportion.
    const auto dimmer = train(aperture(0, 0.25), 2, true);
    ASSERT_EQ(dimmer.stats.splits, fit.stats.splits);
    for (size_t i = 0; i < fit.rates.size(); ++i)
        for (int j : {0, 1}) ASSERT_NEAR(dimmer.rates[i][j] * 0.25, fit.rates[i][j], 1e-6);
}

TEST(ears_retains_positive_support_for_an_unseen_suffix) {
    // A visible edge, a decision, then no recorded light. The next
    // frame can have a bright contribution beyond that same decision.
    std::array<ears::Step, 3> pilot{};
    pilot[0] = {10, 10, 0, 1, 0.001f, 1};
    pilot[1].pixels = -1;
    const auto fit = train(pilot, 3, true);
    ASSERT_EQ(fit.stats.decisions, 1);
    ASSERT_NEAR(fit.stats.terminated, 1 - ears::kMinReach, 1e-7);
    ASSERT_EQ(fit.stats.splits, 0);

    pilot[0].power = 1;
    ASSERT_EQ(train(pilot, 3, true).stats.terminated, 0);

    pilot[0].moment = 0;
    ASSERT_EQ(train(pilot, 3, true).records, 0);
}

TEST(ears_rejects_damaged_pilot_records) {
    auto pilot = aperture(0, 1);
    auto rejected = [&] {
        try {
            train(pilot, 2, true);
            return false;
        } catch (const std::runtime_error&) {
            return true;
        }
    };
    pilot[0].cell = ears::kCells;
    ASSERT_TRUE(rejected());
    pilot[0].cell = 1;
    pilot[1].moment = std::numeric_limits<float>::quiet_NaN();
    ASSERT_TRUE(rejected());
}

TEST(ears_rejects_invalid_policy_parameters) {
    ears::Policy plan;
    auto rejected = [&] {
        try {
            plan.validate();
            return false;
        } catch (const std::invalid_argument&) {
            return true;
        }
    };
    plan.records = -1;
    ASSERT_TRUE(rejected());
    plan.records = 1;
    plan.rates[0][0] = -1;
    ASSERT_TRUE(rejected());
    plan.rates[0][0] = 1;
    plan.rates.back()[1] = std::numeric_limits<float>::infinity();
    ASSERT_TRUE(rejected());
}
