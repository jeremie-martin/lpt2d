#include "ears.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

namespace ears {
namespace {

// The pilot estimates a price for one unit of variance relative to
// one unit of work. Only the choice of where to spend work depends on
// this model. The shader compensates for the actual number of children.
constexpr double kResidual = 0.2; // fraction of raw path variance left by stratification
constexpr double kScatterCost = 0.25; // part of one bounce spent after the decision
constexpr double kBranchOverhead = 1.05; // relative cost of running the branching shader
constexpr size_t kImageSize = 32 * 18;

struct Edge {
    const Step& step;
    double moment, drawing;
    double children = 1.0;

    // Setup and length of a visible deposit. Replay only repeats tracing.
    explicit Edge(const Step& s)
        : step(s), moment(s.moment), drawing(s.pixels > 0 ? 0.5 + s.pixels / 512.0 : 0.0) {}
};

struct Paths {
    std::vector<Edge> edges;
    std::span<const size_t> offsets;
    Stats stats;

    std::span<Edge> operator[](int i) {
        return std::span(edges).subspan(offsets[i], offsets[i + 1] - offsets[i]);
    }
};

template <typename F>
void pixels(uint32_t footprint, F visit) {
    for (int j = 0; j < 3; ++j, footprint >>= 10) {
        const auto pixel = footprint & 1023;
        if (pixel >= kImageSize) throw std::runtime_error("Invalid EARS pilot footprint");
        visit(pixel);
    }
}

// Balance absolute linear-light error with error relative to the local
// light level. The latter matters after the look lifts the shadows. Only
// the pilot contributes to this image, never any of the production rays.
Paths prepare(std::span<const Step> pilot, std::span<const size_t> offsets) {
    Paths paths;
    paths.stats.pilot_rays = int(offsets.size() - 1);
    paths.offsets = offsets;
    paths.edges.reserve(pilot.size());
    std::array<double, kImageSize> image{};
    double light = 0.0, total = 0.0;
    for (const Step& s : pilot) {
        if (!std::isfinite(s.pixels) || !std::isfinite(s.moment) || s.moment < 0 ||
            (s.pixels < 0 && s.moment > 0) ||
            !std::isfinite(s.power) || s.power < 0 || !std::isfinite(s.same) || s.cell >= kCells)
            throw std::runtime_error("Invalid EARS pilot step");
        if (s.power > 0) ++paths.stats.decisions;
        paths.edges.emplace_back(s);
        if (s.moment == 0) continue;
        const double energy = std::sqrt(double(s.pixels) * s.moment);
        pixels(s.footprint, [&](auto p) { image[p] += energy / 3; });
        light += energy;
        total += s.moment;
    }

    if (light > 0) {
        const double floor = 0.05 * light / image.size();
        double relative = 0.0;
        for (auto& edge : paths.edges) {
            if (edge.moment == 0) continue;
            double weight = 0.0;
            pixels(edge.step.footprint, [&](auto p) { weight += 1.0 / (floor + image[p]); });
            edge.moment *= weight;
            relative += edge.moment;
        }
        for (auto& edge : paths.edges)
            edge.moment = 0.5 * (edge.step.moment + edge.moment * (total / relative));
    }
    return paths;
}

struct Costs {
    double work = 0.0, variance = 0.0;
};

// Each cell learns rates per unit of incident power. With absolute
// reach p = power * rate, the cost term p C is proportional to power,
// while M / p is proportional to the second moment divided by power.
struct Cell {
    double moment = 0, conditional = 0, work = 0, replay = 0;
    void add(double power, double m, double v, double cost, double prefix) {
        moment += m / power;
        conditional += v / power;
        work += cost * power;
        replay += prefix * power;
    }
};
using Cells = std::array<Cell, kCells>;

// On an identical suffix the n children share a random phase. At an
// edge reached by a children on average, floor(a) or ceil(a) survive.
// The count variance is f(1-f) instead of a(1-a/n). Subtract the excess
// second moment of the independent estimate, weighted by the probability
// of still following the same specular path. There is only one split.
double lifetime_credit(double n, double same, std::span<const Edge> suffix) {
    double a = n, credit = 0;
    for (const auto& edge : suffix) {
        if (!(same > 0.0)) break;
        const double f = a - std::floor(a);
        const double excess = a * (1.0 - a / n) - f * (1.0 - f);
        credit += same * edge.moment * std::max(0.0, excess) / (a * a);
        a *= edge.children;
        same *= std::clamp(edge.step.same, 0.0f, 1.0f);
    }
    return credit;
}

// Propagate a complete suffix back to each visited surface. In the
// squared image norm we neglect overlap between different edges. For
// two continuations from this surface the shared signal extends only
// as long as they choose the same specular events.
Costs measure(Paths& paths, Cells& cells, Cell& global, bool branching) {
    // All primaries pay for the branching tracer when it is active.
    // The cost of drawing a piece is independent of which tracer wrote it.
    const double trace = branching ? kBranchOverhead : 1.0;
    const double scatter = kScatterCost * trace;
    Costs result;
    for (int i = 0; i < paths.stats.pilot_rays; ++i) {
        auto path = paths[i];
        double raw = 0.0, shared = 0.0, moment = 0.0, cost = 0.0;
        for (size_t j = path.size(); j > 0; --j) {
            const Edge& edge = path[j - 1];
            const Step& s = edge.step;
            shared *= std::clamp(s.same, 0.0f, 1.0f);
            if (s.power > 0) {
                // Roulette in the suffix adds variance even for a
                // completely smooth underlying signal.
                const double v = std::max(0.0, moment - raw + kResidual * (raw - shared));
                const double replay = double(j) * trace - scatter;
                cost += scatter;
                cells[s.cell].add(s.power, moment, v, cost, replay);
                global.add(s.power, moment, v, cost, replay);

                const double n = edge.children;
                if (n > 1) {
                    moment -= (1.0 - 1.0 / n) * v;
                    moment -= lifetime_credit(n, std::clamp(s.same, 0.0f, 1.0f), path.subspan(j));
                    cost += (n - 1.0) * (cost + replay);
                } else {
                    moment /= n;
                    cost *= n;
                }
                cost -= scatter;
            }
            cost += trace + edge.drawing;
            moment += edge.moment;
            shared += edge.moment;
            raw += edge.moment;
        }
        result.work += cost;
        result.variance += std::max(kResidual * raw / kChildren, moment - (1.0 - kResidual) * raw);
    }
    return result;
}

// Given the current rates, play the decisions forward in expectation.
// Reach is the expected multiplicity of the current prefix, including
// roulette before any split. Each primary can branch at most once.
void apply(Paths& paths, Policy& policy) {
    policy.stats = paths.stats;
    double sum = 0.0, sum2 = 0.0;
    for (int i = 0; i < paths.stats.pilot_rays; ++i) {
        double reach = 1.0, records = 0.0;
        double family = 1.0, visible = 0.0;
        bool divided = false;
        for (auto& edge : paths[i]) {
            const Step& s = edge.step;
            if (s.pixels > 0) {
                records += reach;
                // Reaching a later edge implies surviving every earlier
                // decision. For one path E[N²] sums (1 + 2 * earlier)
                // times reach. After a split, count all siblings together
                // for a conservative bound on those cross terms.
                sum2 += reach * (family + 2.0 * visible);
                visible += family;
            }
            edge.children = 1;
            if (s.power == 0 || policy.mode == Mode::Full) continue;
            const auto& rate = policy.rates[s.cell];
            const double n = (s.power * rate[1]) / reach;
            if (policy.mode == Mode::Split && !divided && n * n > 2.0) {
                // For integer k the next branch pays iff n² > k(k+1).
                edge.children = std::clamp(std::ceil(std::sqrt(n * n + 0.25) - 0.5), 2.0, double(kChildren));
                family = edge.children;
                divided = true;
                ++policy.stats.splits;
            } else {
                // Match the shader's strict threshold on the 24-bit grid.
                constexpr double ticks = 1u << 24;
                const double target = std::ceil(std::max(kMinReach, s.power * rate[0]) * ticks) / ticks;
                edge.children = std::min(target / reach, 1.0);
                policy.stats.terminated += reach * (1.0 - edge.children);
            }
            reach *= edge.children;
        }
        sum += records;
    }
    // Leave headroom for estimation error. This is only a sizing hint.
    // The renderer checks the actual count before depositing a batch.
    const double count = paths.stats.pilot_rays;
    const double mean = sum / count;
    const double variance = std::max(0.0, sum2 / count - mean * mean);
    const double estimate = std::ceil(mean + 4.0 * std::sqrt(variance / count));
    policy.records = int(std::clamp(estimate, 1.0, double(std::numeric_limits<int>::max())));
}

struct Model {
    Cells cells;
    Cell global;
    Costs costs;
};

Model price(Paths& paths, Policy& policy) {
    apply(paths, policy);
    Model model;
    model.costs = measure(paths, model.cells, model.global, policy.stats.splits > 0);
    policy.stats.work = model.costs.work;
    policy.stats.variance = model.costs.variance;
    if (!(policy.stats.variance > 0.0)) policy.records = 0;
    return model;
}

// Compare all iterates on the same paths. An update from cell averages
// is a proposal, especially when some powers in the cell saturate.
bool solve(Paths& paths, Model model, bool split, Policy& best) {
    Policy policy;
    policy.mode = split ? Mode::Split : Mode::Roulette;
    bool branched = false;
    for (int pass = 0; pass < 2; ++pass) {
        const auto& [cells, global, costs] = model;
        const double scale = std::sqrt(costs.work / costs.variance);
        const double prior = std::min(1.0, 16.0 / paths.stats.decisions);
        for (size_t j = 0; j < cells.size(); ++j) {
            // Shrink the roulette estimate towards the global one. Only
            // local evidence of conditional variance can justify a split.
            const Cell& c = cells[j];
            const double work = c.work + prior * global.work;
            const double replay = c.replay + prior * global.replay;
            const double r = scale * std::sqrt((c.moment + prior * global.moment) / work);
            const double s = split ? scale * std::sqrt(c.conditional / (work + replay)) : 0.0;
            auto& rate = policy.rates[j];
            const double mix = pass == 0 ? 1.0 : 0.65;
            // A pilot can miss a bright continuation, especially after
            // an edit. Roulette may raise its power to one, never higher.
            const auto update = [mix](float old, double value) {
                const double blended = std::lerp(double(old), value, mix);
                return float(std::min(blended, double(std::numeric_limits<float>::max())));
            };
            rate[0] = std::max(1.0f, update(rate[0], r));
            rate[1] = update(rate[1], s);
        }
        model = price(paths, policy);
        branched |= policy.stats.splits > 0;
        if (policy.stats.score() < best.stats.score()) {
            best = policy;
            if (best.mode == Mode::Split && !best.stats.splits) best.mode = Mode::Roulette;
        }
    }
    return branched;
}

} // namespace

void Policy::validate() const {
    if (records < 0) throw std::invalid_argument("Invalid EARS record estimate");
    for (const auto& cell : rates)
        for (const float rate : cell)
            if (!std::isfinite(rate) || rate < 0)
                throw std::invalid_argument("Invalid EARS continuation rate");
}

void Pilot::append(std::span<const Step> batch, int depth) {
    constexpr size_t limit = std::numeric_limits<int>::max();
    if (depth < 1 || batch.empty() || batch.size() % depth ||
        batch.size() > limit - steps_.size() || batch.size() / depth > limit - (offsets_.size() - 1))
        throw std::invalid_argument("Invalid EARS pilot dimensions");
    for (; !batch.empty(); batch = batch.subspan(depth)) {
        const auto row = batch.first(depth);
        const auto end = std::ranges::find(row, 0.0f, &Step::pixels);
        steps_.insert(steps_.end(), row.begin(), end);
        offsets_.push_back(steps_.size());
    }
}

Policy Pilot::fit(bool allow_splitting) const {
    if (offsets_.size() == 1) throw std::invalid_argument("Empty EARS pilot");
    auto paths = prepare(steps_, offsets_);
    Policy best;
    const Model full = price(paths, best);
    if (!paths.stats.decisions || !(best.stats.variance > 0)) {
        best.mode = Mode::Weighted; // no evidence for replacing ordinary roulette
        return best;
    }
    if (solve(paths, full, allow_splitting, best)) solve(paths, full, false, best);
    return best;
}

Policy Pilot::evaluate(Policy policy) const {
    if (offsets_.size() == 1) throw std::invalid_argument("Empty EARS pilot");
    policy.validate();
    if (policy.mode == Mode::Weighted)
        throw std::invalid_argument("The pilot observes paths before ordinary roulette");
    auto paths = prepare(steps_, offsets_);
    price(paths, policy);
    return policy;
}

} // namespace ears
