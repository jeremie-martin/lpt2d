#include "light_layers.h"

#include "gl_shader_utils.h"
#include "linespace.h"
#include "scene.h"
#include "shaders.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

namespace {

struct Source {
    GPULighting lighting;
    double power;
    int64_t rays = 0;

    // Readback applies total_power / total_rays. Convert to this source's
    // power per ray before summing, for both drawn light and raw paths.
    float gain(double total_power, int64_t total_rays) const {
        return (float)((power / total_power) * ((double)total_rays / rays));
    }
};

// Retain the placement and the spectrum. In particular a whole neon, even
// one made of many pieces, is a single source. Unit intensity also keeps
// its internal distribution independent of the animated brightness.
Source lamp(const Light& light, const Transform2D& placed) {
    const double intensity = std::visit([](const auto& l) { return l.intensity; }, light);
    GPULighting gpu(light, placed);
    const double power = intensity * gpu.total_power;
    return {std::move(gpu), power};
}

std::vector<Source> sources(const Scene& scene, const Bounds& bounds, Canvas canvas,
                            const std::vector<SurfaceEmitter>& emitters, const std::vector<size_t>& lamps) {
    std::vector<Source> out;
    for_each_placed_light(scene, [&](size_t i, const Light& l, const Transform2D& placed) {
        if (out.size() < lamps.size() && lamps[out.size()] == i)
            out.push_back(lamp(l, placed));
    });
    if (out.size() != lamps.size()) return {}; // the reference's lamps no longer exist
    GPULighting rest(scene, bounds, canvas, emitters, lamps);
    const double power = rest.total_power;
    out.push_back({std::move(rest), power});
    return out;
}

// Allocate at least one ray per measured source and distribute the rest by
// largest remainder. Keep its share through a fade to black. Redistributing it
// at zero would suddenly change the noise of every other lamp.
bool allocate(std::vector<Source>& parts, const std::vector<double>& shares, int64_t rays) {
    if (parts.size() != shares.size()) return false;
    double sum = 0.0;
    int64_t count = 0;
    bool lit = false;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (parts[i].power > 0.0) {
            lit = true;
            if (!(shares[i] > 0.0)) return false; // a new source needs ordinary weighted tracing
        }
        if (!(shares[i] > 0.0)) continue;
        sum += shares[i];
        ++count;
    }
    if (!lit || count > rays) return false;
    std::vector<std::pair<double, size_t>> fractions;
    int64_t left = rays;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (!(shares[i] > 0.0)) continue;
        const double n = (rays - count) * shares[i] / sum;
        parts[i].rays = 1 + (int64_t)n;
        fractions.emplace_back(std::floor(n) - n, i);
        left -= parts[i].rays;
    }
    std::sort(fractions.begin(), fractions.end());
    for (int64_t i = 0; i < left; ++i) ++parts[fractions[i].second].rays;
    for (auto& part : parts)
        if (!(part.power > 0.0)) part.rays = 0; // zero contribution, no work
    return true;
}

void trace(Renderer& r, const TraceConfig& cfg, int64_t rays) {
    r.clear();
    for (FrameTrace steps(r, cfg, rays); !steps.done();) steps.step();
}

// A separate scramble per source, fixed across changes in its intensity.
uint32_t stream(size_t i) { return 0x9e3779b9u * (uint32_t)(i + 1); }

} // namespace

std::vector<size_t> LightLayers::brightest(const Scene& scene, size_t limit) {
    std::vector<std::pair<double, size_t>> ranked;
    for_each_placed_light(scene, [&](size_t i, const Light& light, const Transform2D& placed) {
        double emitted = std::visit([](const auto& l) { return l.intensity; }, light);
        if (emitted > 0 && std::holds_alternative<NeonLight>(light))
            emitted *= GPULighting(light, placed).total_power;
        if (emitted > 0) ranked.emplace_back(-emitted, i);
    });
    // Break ties by scene position and keep the chosen lamps in scene order.
    if (ranked.size() > limit) {
        std::nth_element(ranked.begin(), ranked.begin() + limit, ranked.end());
        ranked.resize(limit);
    }
    std::vector<size_t> lamps;
    lamps.reserve(ranked.size());
    for (auto [_, index] : ranked) lamps.push_back(index);
    std::sort(lamps.begin(), lamps.end());
    return lamps;
}

SamplingPlan LightLayers::measure(Renderer& r, const Shot& shot, TraceConfig cfg, int64_t rays,
                                  std::vector<size_t> lamps) {
    const double power = r.total_power_;
    if (!std::isfinite(power)) throw std::invalid_argument("Renderer: the lights are too bright together");
    SamplingPlan plan;
    plan.lamps_ = std::move(lamps);

    // The sky encloses the authored frame, even when a smaller pilot raster
    // has a slightly different aspect ratio after rounding.
    const auto parts = sources(shot.scene, r.view(), shot.canvas, r.emitters_, plan.lamps_);
    plan.shares_.resize(parts.size());
    if (!(power > 0.0)) return plan;
    if (std::count_if(parts.begin(), parts.end(), [](const Source& s) { return s.power > 0.0; }) == 1) {
        for (size_t i = 0; i < parts.size(); ++i) plan.shares_[i] = parts[i].power > 0.0 ? 1.0 : 0.0;
        return plan;
    }

    // Use the same stream per source as production. The frame hash is
    // bijective, so negative probe frames cannot repeat a timeline frame.
    // The noise estimate uses -2 and -1. The shared scale cancels.
    cfg.seed_mode = SeedMode::Decorrelated;
    cfg.intensity = 1.0f;
    std::vector<double> brightness((size_t)r.width() * r.height());
    std::vector<std::vector<double>> errors(parts.size());
    std::vector<float> a, b;
    for (size_t i = 0; i < parts.size(); ++i) {
        auto& p = parts[i];
        if (!(p.power > 0.0)) continue;
        r.set_lights(p.lighting, stream(i));
        const auto probe = [&](int frame, std::vector<float>& out) {
            cfg.frame = frame;
            trace(r, cfg, rays);
            r.read_light(out);
            plan.pilot_rays_ += rays;
        };
        probe(-4, a);
        probe(-3, b);
        const double scale = p.power / p.lighting.total_power;
        errors[i].resize(brightness.size());
        for (size_t j = 0; j < brightness.size(); ++j) {
            for (size_t c = 3 * j; c < 3 * j + 3; ++c) {
                brightness[j] += 0.5 * (std::abs(double(a[c])) + std::abs(double(b[c]))) * scale;
                const double delta = (double(a[c]) - b[c]) * scale;
                errors[i][j] += delta * delta;
            }
        }
    }

    // For independent estimates with variance v_i/n_i, allocating in
    // proportion to sqrt(v_i) minimises the total variance at fixed N.
    // Measure it after a square-root response: the squared slope is
    // proportional to 1/brightness. Retain support for faint or missed paths.
    const double average = std::accumulate(brightness.begin(), brightness.end(), 0.0) / brightness.size();
    constexpr double kDarkFloor = 0.04; // limit the leverage of near-black pixels
    constexpr double kMinimumShare = 0.05; // fraction of the ordinary power allocation
    double total = 0.0;
    for (size_t i = 0; i < parts.size(); ++i) {
        double variance = 0.0;
        for (size_t j = 0; j < errors[i].size(); ++j)
            if (brightness[j] > 0.0) variance += errors[i][j] / (brightness[j] + average * kDarkFloor);
        plan.shares_[i] = std::sqrt(variance);
        total += plan.shares_[i];
    }
    if (!std::isfinite(total)) throw std::runtime_error("Renderer: non-finite light in sampling probes");
    for (size_t i = 0; i < parts.size(); ++i) {
        const double prior = parts[i].power / power;
        plan.shares_[i] = total > 0.0 ? std::max(plan.shares_[i] / total, kMinimumShare * prior) : prior;
    }
    const double sum = std::accumulate(plan.shares_.begin(), plan.shares_.end(), 0.0);
    for (auto& f : plan.shares_) f /= sum;
    return plan;
}

LightLayers::~LightLayers() {
    release();
    if (program_) glDeleteProgram(program_);
}

bool LightLayers::paths(Renderer& r, const Shot& shot, const TraceConfig& cfg, int64_t rays,
                        Renderer::Paths& out) const {
    if (plan_.lamps_.empty()) return false;
    auto parts = sources(shot.scene, r.view(), shot.canvas, r.emitters_, plan_.lamps_);
    if (!allocate(parts, plan_.shares_, rays)) return false;
    const double power = r.total_power_;
    for (size_t i = 0; i < parts.size(); ++i) {
        const auto& p = parts[i];
        if (!p.rays) continue;
        const size_t start = out.rows.size();
        r.set_lights(p.lighting, stream(i));
        r.append_paths(cfg, p.rays, out);
        const float gain = p.gain(power, rays);
        for (size_t j = start; j < out.rows.size(); j += kSegmentFloats)
            for (size_t c = 4; c < 10; ++c) out.rows[j + c] *= gain;
    }
    return true;
}

void LightLayers::release() {
    for (auto& s : saved_) s.target.drop();
    saved_.clear();
    sum_.drop();
}

void LightLayers::init(int width, int height) {
    if (sum_.fbo) return;
    if (!program_) {
        program_ = build_gl_program({{GL_VERTEX_SHADER, postprocess_vert}, {GL_FRAGMENT_SHADER, light_add_frag}},
                                    "light_add");
        if (!program_) throw std::runtime_error("Renderer: could not build the light summation shader");
        gain_ = glGetUniformLocation(program_, "uGain");
    }
    // A cached image is optional. Bound its cost even at high resolutions,
    // allowing for drivers that store RGB as RGBA. Keep the most rays first.
    constexpr size_t budget = 512u << 20;
    const size_t limit = budget / (size_t(width) * height * 4 * sizeof(float));
    const auto& shares = plan_.shares_;
    std::vector<size_t> by_cost(shares.size());
    std::iota(by_cost.begin(), by_cost.end(), 0);
    std::stable_sort(by_cost.begin(), by_cost.end(), [&](size_t a, size_t b) { return shares[a] > shares[b]; });
    saved_.resize(shares.size());
    for (size_t i = 0; i < std::min(limit, by_cost.size()); ++i) saved_[by_cost[i]].cache = true;
    if (!sum_.create(width, height)) {
        release();
        throw std::runtime_error("Renderer: the GPU cannot hold the sum of the lights");
    }
}

bool LightLayers::Saved::prepare_cache(Renderer& r) {
    if (!cache) return false;
    if (target.fbo) return true;
    check_gl("Renderer: tracing the light layer failed");
    if (target.create(r.width(), r.height())) return true;

    // The working image already holds this layer. Keep drawing it
    // directly until the next resize. Propagate unrelated GPU errors.
    target.drop();
    cache = false;
    const auto error = glGetError();
    if (error != GL_NO_ERROR && error != GL_OUT_OF_MEMORY)
        throw std::runtime_error("Renderer: light cache failed with OpenGL error " + std::to_string(error));
    r.finish(); // check for a context reset
    return false;
}

std::optional<int64_t> LightLayers::render(Renderer& r, const Shot& shot, const TraceConfig& cfg, bool animation,
                                            bool reuse) {
    if (!reuse)
        for (auto& saved : saved_) saved.lighting.reset();
    if (plan_.lamps_.empty()) return {};
    auto parts = sources(shot.scene, r.view(), shot.canvas, r.emitters_, plan_.lamps_);
    const int64_t rays = shot.trace.rays;
    if (!allocate(parts, plan_.shares_, rays)) return {};
    const int width = r.width(), height = r.height();
    const double power = r.total_power_;
    if (!std::isfinite((float)(power * cfg.intensity)))
        throw std::invalid_argument("Renderer: the lights are too bright together");
    init(width, height);

    int64_t fresh = 0;
    bool first = true;
    for (size_t i = 0; i < parts.size(); ++i) {
        auto& p = parts[i];
        if (!p.rays) continue;
        auto& saved = saved_[i];
        GLuint input = saved.target.texture;
        if (!saved.lighting || saved.rays != p.rays || !saved.lighting->same_distribution(p.lighting)) {
            r.set_lights(p.lighting, stream(i));
            trace(r, cfg, p.rays);
            fresh += p.rays;
            input = r.light_.texture;
            if (animation && saved.prepare_cache(r)) {
                std::swap(saved.target, r.light_);
                saved.lighting = std::move(p.lighting);
                saved.rays = p.rays;
            }
        }
        glUseProgram(program_);
        glUniform1f(gain_, p.gain(power, rays));
        glBindFramebuffer(GL_FRAMEBUFFER, sum_.fbo);
        glViewport(0, 0, width, height);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, input);
        if (first) {
            glDisable(GL_BLEND);
            first = false;
        } else {
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFunc(GL_ONE, GL_ONE);
        }
        glBindVertexArray(r.pp_vao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glDisable(GL_BLEND);
        check_gl("Renderer: adding the light layers failed");
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    std::swap(sum_, r.light_);
    if (fresh) r.set_lights(*r.lighting_, 0);
    r.denoised_at_.reset();
    r.total_rays_ = rays;
    r.intensity_ = cfg.intensity;
    return fresh;
}
