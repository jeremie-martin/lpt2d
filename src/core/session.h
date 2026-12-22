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
    // segments in line space (docs/LINE_SPACE.md), which is both faster and
    // closer to the exact image than drawing them as blended quads; pass
    // false for the quad pipeline, which needs far less GPU memory.
    RenderSession(int width, int height, bool half_float = false, bool line_space = true);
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

    // The light of the most recently traced frame before the look is
    // applied: linear sRGB floats, three per pixel, top row first, per traced
    // ray. For measuring renders against each other or against a reference
    // without tone mapping and 8-bit rounding in the way.
    std::vector<float> read_light();

    // Trace `rays` rays of a shot and return the straight pieces of their
    // paths without drawing anything: ten floats each (start x, y, end x, y,
    // colour at the start, colour at the end), in no particular order. Paths
    // are followed well beyond the camera's view. Colour is white-normalised
    // XYZ per ray: a ray of a full-spectrum light sets out as (1, 1, 1). This
    // is the tracer on its own, for checking it against optics.
    std::vector<float> trace_paths(const Shot& shot, int rays, int frame = 0);

    void close();
    void resize(int width, int height);
    int width() const;
    int height() const;
    // False when line space was not asked for or the GPU cannot hold it at
    // this size, in which case the session draws quads.
    bool uses_line_space() const;

private:
    struct Impl;
    RenderResult develop_result(const PostProcess& pp, bool analyze,
                                std::chrono::steady_clock::time_point t0);
    void use() const;

    std::unique_ptr<Impl> impl_;
};
