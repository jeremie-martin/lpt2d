// EARS on the GPU: a pilot is traced here, and a fitted policy installed for
// the renders that follow. The fit itself is in ears.cpp, what a ray does
// with the rates in ears.glsl.
#include "renderer.h"

#include "scene.h"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>

void Renderer::clear_ears() {
    uploaded_ = false;
    if (policy_.table) glDeleteBuffers(1, &policy_.table);
    policy_ = {};
    records_per_ray_ = 0;
}

void Renderer::set_ears(const ears::Policy& policy) {
    if (sampling_ != Sampling::Weighted) throw std::invalid_argument("EARS requires weighted sampling");
    policy.validate();
    if (policy.mode == ears::Mode::Full || policy.mode == ears::Mode::Weighted) {
        clear_ears();
        if (policy.mode == ears::Mode::Full) policy_.pass = EarsPass::Full;
        records_per_ray_ = policy.records;
        return;
    }
    if (policy.mode == ears::Mode::Split)
        limits_.require_storage(14, "EARS splitting");
    else
        limits_.require_storage(13, "EARS roulette");
    TraceBuffer table;
    table.reserve(sizeof(policy.rates), GL_STATIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, table.id);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(policy.rates), policy.rates.data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    check_gl("Renderer: could not upload EARS policy");
    uploaded_ = false;
    std::swap(policy_.table, table.id);
    records_per_ray_ = policy.records;
    policy_.pass = policy.mode == ears::Mode::Split ? EarsPass::Split : EarsPass::Roulette;
    policy_.reserve_all_children = false;
}

ears::Pilot Renderer::trace_pilot(const Shot& shot, const Bounds& bounds, const TraceConfig& cfg, int rays, uint32_t seed) {
    if (sampling_ != Sampling::Weighted)
        throw std::invalid_argument("EARS requires weighted sampling");
    const auto limit = trace_limit(cfg.depth, EarsPass::Pilot);
    // Limit the whole fit independently of what fits in a single GPU block.
    constexpr int64_t max_slots = kTraceBytes / sizeof(ears::Step);
    if (rays < 1 || int64_t(rays) * cfg.depth > max_slots)
        throw std::invalid_argument("EARS pilot exceeds the trace budget");
    upload_scene(shot.scene, bounds, shot.canvas, ray_grid(shot.trace.rays), Output::Pilot);
    ears::Pilot pilot;

    // A path owns one row. Stage at most 4 MiB at once (or a single
    // longer path) and discard unused tails as each batch arrives.
    constexpr int slots = (4 << 20) / sizeof(ears::Step);
    const int rows = std::clamp(slots / cfg.depth, 1, std::min(rays, int(limit.rays)));
    const size_t count = size_t(rows) * cfg.depth;
    auto steps = std::make_unique_for_overwrite<ears::Step[]>(count);
    TraceBuffer buffer;
    buffer.reserve(count * sizeof(ears::Step), GL_STREAM_READ);
    for (int first = 0; first < rays; first += rows) {
        const int batch = std::min(rows, rays - first);
        const size_t n = size_t(batch) * cfg.depth;
        const auto bytes = GLsizeiptr(n * sizeof(ears::Step));
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer.id);
        glClearBufferSubData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, 0, bytes, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
        check_gl("Renderer: could not initialize EARS pilot");
        const PilotBatch output{buffer.id, GLuint(first), 0xf8676c85u ^ seed};
        trace(cfg, batch, limit, &output);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer.id);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, bytes, steps.get());
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        check_gl("Renderer: could not read EARS pilot");
        pilot.append({steps.get(), n}, cfg.depth);
    }
    uploaded_ = false;
    return pilot;
}
