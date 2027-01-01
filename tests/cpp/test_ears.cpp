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

TEST(ears_can_keep_full_continuation_when_a_cell_mixes_saturated_powers) {
    // Both paths start outside the view. Only the weak one brings light
    // into the image. The strong one is already kept at every proposed rate.
    const ears::Step rows[] = {
        {0, -1, 0, 0, 0.01f, 0}, {1, 128, 0, 0, 0, 0},
        {0, -1, 0, 0, 1, 0}, {0, -1, 0, 0, 0, 0},
    };
    ears::Pilot pilot;
    pilot.append(rows, 2);
    auto fit = pilot.fit(false);
    ASSERT_TRUE(fit.mode == ears::Mode::Full);
    ASSERT_EQ(fit.stats.terminated, 0);
    ASSERT_NEAR(fit.stats.score(), 0.95, 1e-6);
    ears::Policy proposal;
    proposal.mode = ears::Mode::Roulette;
    proposal.rates[0][0] = 24.0526f;
    ASSERT_NEAR(pilot.evaluate(proposal).stats.score(), 10.8484, 0.001);
}

TEST(ears_keeps_a_better_intermediate_update) {
    const ears::Step rows[] = {
        {32, 128, 0, 0, 0.01f, 1}, {1, 128, 0, 0, 0, 0},
        {0, -1, 0, 0, 0.03f, 1}, {0, -1, 0, 0, 0, 0},
    };
    auto fit = train(rows, 2, false);
    ASSERT_TRUE(fit.mode == ears::Mode::Roulette);
    // Full continuation costs 36.3. The second update costs 35.7751.
    ASSERT_NEAR(fit.stats.score(), 35.0575, 0.001);
}

TEST(ears_prices_visible_length_the_same_in_each_child_and_each_primary) {
    // Both branches draw one visible edge apiece. Lengthening them
    // changes drawing work without changing any tracing or replay.
    const auto work = [](float pixels, bool split) {
        const ears::Step rows[] = {
            {0, -1, 0, 0, 1, 0}, {1, pixels, 0, 0, 0, 0},
        };
        ears::Pilot pilot;
        pilot.append(rows, 2);
        ears::Policy policy;
        policy.mode = split ? ears::Mode::Split : ears::Mode::Full;
        policy.rates[0] = {1, 2};
        const auto evaluated = pilot.evaluate(policy);
        ASSERT_EQ(evaluated.stats.splits, int(split));
        return evaluated.stats.work;
    };
    const double one = work(640, false) - work(128, false);
    ASSERT_TRUE(one > 0);
    ASSERT_NEAR(work(640, true) - work(128, true), 2 * one, 1e-6);
}

TEST(ears_record_headroom_includes_jointly_retained_suffixes) {
    // Every pilot ray is identical. The number of visible records is
    // 1 or 9 with equal probability. E[N] = 5, SD[N] = 4.
    std::array<ears::Step, 9 * 64> rows{};
    for (size_t i = 0; i < rows.size(); ++i) {
        rows[i] = {1, 1, 0, 0, 0, 1};
        if (i % 9 == 0) rows[i].power = 0.5f;
    }
    ears::Pilot pilot;
    pilot.append(rows, 9);
    ears::Policy roulette;
    roulette.mode = ears::Mode::Roulette;
    roulette.rates[0][0] = 1;
    ASSERT_EQ(pilot.evaluate(roulette).records, 7); // 5 + 4 * 4 / sqrt(64)
    ASSERT_EQ(pilot.evaluate({}).records, 9);
}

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
