#pragma once

#include "renderer.h"

#include <cstdint>
#include <chrono>
#include <memory>
#include <vector>

struct Bounds;
struct PostProcess;
struct Scene;
struct Shot;
struct TraceConfig;

struct RenderResult {
    std::vector<uint8_t> pixels; // RGB8, width * height * 3 bytes
    int width = 0;
    int height = 0;
    int64_t total_rays = 0;
    float max_hdr = 0.0f;
    ImageStats metrics;      // compact image stats (= analysis.image)
    FrameAnalysis analysis;  // full frame analysis: image + debug + point-light appearance
    double time_ms = 0.0; // wall-clock milliseconds for render_frame
};

class RenderSession {
public:
    // `half_float` accumulates in RGBA16F. `line_space` accumulates traced
    // segments in line space instead of drawing them as quads: several times
    // faster on long renders, at about 40-55 dB PSNR from the quad result.
    RenderSession(int width, int height, bool half_float = false, bool line_space = false);
    ~RenderSession();

    RenderSession(const RenderSession&) = delete;
    RenderSession& operator=(const RenderSession&) = delete;
    RenderSession(RenderSession&&) noexcept;
    RenderSession& operator=(RenderSession&&) noexcept;

    // Render a complete frame from a Shot.
    // Resolves camera bounds, converts Look → PostProcess, traces rays, post-processes.
    //
    // `analyze` controls whether the result carries full FrameAnalysis
    // (debug image statistics + per-light appearance). When false, only compact
    // image stats in `result.metrics` are populated.
    RenderResult render_shot(const Shot& shot, int frame = 0, bool analyze = false);

    // Render with pre-resolved parameters (for animation loops).
    RenderResult render_frame(const Scene& scene, const Bounds& bounds,
                              const TraceConfig& trace_cfg, const PostProcess& pp,
                              int64_t total_rays, bool analyze = false);

    // Re-run post-processing on the most recently traced frame without
    // re-uploading scene data or tracing rays.
    RenderResult postprocess(const PostProcess& pp, bool analyze = false);

    void close();
    void resize(int width, int height);
    int width() const;
    int height() const;

private:
    struct Impl;
    RenderResult develop_result(const PostProcess& pp, bool analyze,
                                std::chrono::steady_clock::time_point t0);
    std::unique_ptr<Impl> impl_;
};
