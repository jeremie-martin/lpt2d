#pragma once

#include "session.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

struct Scene;

// A lamp's contribution is linear in its intensity until the look is
// applied. Measure noise and trace at unit intensity. Use current powers
// only when combining the layers.
class LightLayers {
public:
    explicit LightLayers(const SamplingPlan& plan) : plan_(plan) {}
    ~LightLayers();
    LightLayers(const LightLayers&) = delete;
    LightLayers& operator=(const LightLayers&) = delete;

    static std::vector<size_t> brightest(const Scene& scene, size_t limit);
    static SamplingPlan measure(Renderer& r, const Shot& shot, TraceConfig cfg, int64_t rays,
                                std::vector<size_t> lamps);
    void release();
    // Returns the number of newly traced rays, or nothing to trace the whole scene as usual.
    std::optional<int64_t> render(Renderer& r, const Shot& shot, const TraceConfig& cfg, bool animation, bool reuse);
    bool paths(Renderer& r, const Shot& shot, const TraceConfig& cfg, int64_t rays, Renderer::Paths& out) const;

private:
    struct Saved {
        Renderer::Target target;
        bool cache = false;
        std::optional<GPULighting> lighting;
        int64_t rays = 0;
        bool prepare_cache(Renderer& r);
    };
    SamplingPlan plan_;
    std::vector<Saved> saved_;
    Renderer::Target sum_;
    GLuint program_ = 0;
    GLint gain_ = -1;
    void init(int width, int height);
};
