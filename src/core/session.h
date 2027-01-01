#pragma once

#include "headless.h"
#include "measure.h"
#include "renderer.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

struct Bounds;
struct Look;
struct Scene;
struct Shot;
struct TraceConfig;

struct RenderResult {
    std::vector<uint8_t> pixels; // RGB8, width * height * 3 bytes
    int width = 0;
    int height = 0;
    int64_t total_rays = 0;
    int64_t traced_rays = 0; // the part of total_rays traced on this call
    double time_ms = 0.0; // wall-clock milliseconds of the frame, without setting up its size
};

struct RayEstimate {
    int64_t rays;          // recommended production budget, capped at the shot's count
    int64_t pilot_rays;    // total traced by the two probes
    double pilot_noise;    // RMS noise of one probe, in displayed RGB8 codes
    double predicted_noise; // expected noise at the recommended budget
};

// A fixed allocation learned from a representative shot. Only the allocation
// travels between sessions, never an image or a GL resource.
class SamplingPlan {
public:
    static SamplingPlan measure(const Shot& shot, int64_t rays, int max_lamps);
    int64_t pilot_rays() const { return pilot_rays_; }
    // Positions in for_each_light order. The last share is for all remaining
    // lamps, the sky and emissive surfaces together.
    const std::vector<size_t>& lamps() const { return lamps_; }
    const std::vector<double>& shares() const { return shares_; }

private:
    friend class LightLayers;
    SamplingPlan() = default;
    int64_t pilot_rays_ = 0;
    std::vector<size_t> lamps_;
    std::vector<double> shares_;
};

// The GPU submissions a frame's rays are traced and accumulated in.
// RenderSession runs them all; a caller that has to stay responsive meanwhile
// (the GUI's export) takes them one at a time and arrives at the same frame.
// The scene must be uploaded to `renderer` and its accumulation cleared first.
class FrameTrace {
public:
    FrameTrace(Renderer& renderer, const TraceConfig& cfg, int64_t total_rays);

    bool done() const { return remaining_ <= 0; }
    int64_t remaining() const { return remaining_; }
    // Trace and accumulate the next submission and wait for it. Throws if the GPU reset the context.
    void step();

private:
    Renderer* renderer_;
    TraceConfig cfg_;
    int64_t total_, remaining_;
};

class RenderSession {
public:
    // Throws when the GPU cannot hold an image of this size in line space
    // (docs/LINE_SPACE.md), where traced segments are accumulated.
    // `profiling` measures what the frames' time goes to: see profile().
    explicit RenderSession(int width, int height, Profiling profiling = Profiling::Off,
                           Sampling sampling = Sampling::Standard);
    RenderSession(int width, int height, Profiling profiling, const SamplingPlan& plan);
    RenderSession(int width, int height, Profiling profiling, const ears::Policy& plan);
    ~RenderSession();

    RenderSession(const RenderSession&) = delete;
    RenderSession& operator=(const RenderSession&) = delete;
    RenderSession(RenderSession&&) noexcept;
    RenderSession& operator=(RenderSession&&) noexcept;

    // Render a complete frame from a Shot.
    // Resolves camera bounds, traces rays, applies the look.
    RenderResult render_shot(const Shot& shot, int frame = 0);

    // The same without the picture, for its light (read_light) or its measures (measure).
    void trace_shot(const Shot& shot, int frame = 0);

    // Keep an owned snapshot so in-place edits between animation frames are visible.
    RenderResult render_animation_frame(Shot shot, int frame);

    // Fit a continuation policy to an independent pilot on a representative
    // shot. Reuse it until retrained or cleared. Both discard the last frame.
    // A numeric control uses a fixed roulette rate and estimates only
    // the storage it needs, so it can be timed with comparable batches.
    using Continuation = std::variant<ears::Mode, float>;
    ears::Policy train_ears(const Shot& shot, int rays = ears::kPilotRays,
                            Continuation method = ears::Mode::Split, uint32_t seed = 0);
    void clear_ears();

    // Measure noise with two independent probes. The session keeps the second
    // probe as its last frame. Neither contributes rays to the final picture.
    RayEstimate estimate_rays(Shot shot, double rgb_noise, int64_t pilot_rays);

    // Apply another look to the most recently traced frame, without tracing it again.
    RenderResult postprocess(const Look& look);

    // Measure the picture last rendered, traced or postprocessed (measure.h), where it is on the GPU.
    Measures measure(const MeasureRequest& request);
    // The pixels whose middle is inside a closed shape: the one of that id, or those of that
    // material. A byte a pixel of the shot's canvas, top row first, not 0 inside. Renders nothing,
    // and leaves the last frame as it is.
    enum class RegionOf { Shape, Material };
    std::vector<uint8_t> region(const Shot& shot, RegionOf kind, const std::string& name);


    // The light of the most recently traced frame before the look is
    // applied: linear sRGB floats, three per pixel, top row first, per traced
    // ray. For measuring renders against each other or against a reference
    // without tone mapping and 8-bit rounding in the way.
    // At an `exposure`: denoised for a look with that one, of a shot whose trace asks for it.
    std::vector<float> read_light(std::optional<float> exposure = {});
    // What the denoiser knows of that frame besides its light: a number for the bodies each pixel is in, top
    // row first, and what one ray going once across a pixel brings. For training and checking it.
    struct DenoiserInput {
        std::vector<float> bodies;
        float a_ray = 0;
    };
    DenoiserInput denoiser_input();
    // What the time of the frames rendered since the session last changed size went to, if the
    // session measures it.
    RenderProfile profile();

    // Trace `rays` rays of a shot and return the straight pieces of their
    // paths without drawing anything: kSegmentFloats each (linespace.h: start,
    // end, colour at each, how far behind the start the ray meets its neighbours, the ray's number),
    // in no particular order. Paths
    // are followed well beyond the camera's view. Colour is white-normalised
    // XYZ per ray: a ray of a full-spectrum light sets out as (1, 1, 1). This
    // is the tracer on its own, for checking it against optics.
    // The limit applies to the whole result across batches and lights.
    std::vector<float> trace_paths(const Shot& shot, int rays, int frame = 0,
                                   size_t max_bytes = Renderer::Paths::kDefaultBytes);

    void close();
    void resize(int width, int height);
    int width() const;
    int height() const;

private:
    friend class SamplingPlan;
    struct Impl;
    enum class Update { Scene, Lighting, View };
    struct Purpose {
        bool shown = false;     // not for its light alone: a denoiser that does not fit is refused before tracing
        bool animation = false; // layers are kept for the next frame
    };
    void trace_frame(const Shot& shot, int frame, Update update, Purpose purpose);
    RenderResult develop_result(const Look& look, std::chrono::steady_clock::time_point t0);
    void use() const;

    std::unique_ptr<Impl> impl_;
};

// Measures pictures that are in memory. It has a GL context of its own and no renderer. Any thread
// may use it, one at a time.
class MeasureSession {
public:
    MeasureSession();
    ~MeasureSession();
    MeasureSession(const MeasureSession&) = delete;
    MeasureSession& operator=(const MeasureSession&) = delete;

    Measures measure(const Picture& picture, const MeasureRequest& request);

private:
    HeadlessGL gl_;
    std::unique_ptr<Measurer> measurer_;
};
