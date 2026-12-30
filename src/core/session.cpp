#include "session.h"

#include "geometry.h"
#include "headless.h"
#include "renderer.h"
#include "scene.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

constexpr int64_t kTraceLineSegBytes = 40;
constexpr int64_t kTraceOutputBudgetBytes = 512ll * 1024ll * 1024ll;

// Batches traced and accumulated per GPU submission. Each submission is
// waited for, so this bounds how long one runs: the kernel cancels work that
// holds the GPU for too long (20 s on Intel), which used to return an empty
// frame without an error. The count never depends on timing, so a frame is
// split the same way on every run.
int batches_per_submission(const TraceConfig& cfg, int records) {
    constexpr int kMaxBatches = 16;
    const int64_t batch = std::max<int64_t>(1, cfg.batch_size);
    const int64_t depth = std::max<int64_t>(1, cfg.depth) * records;
    const int64_t fit = std::max<int64_t>(1, kTraceOutputBudgetBytes / (batch * depth * kTraceLineSegBytes));
    return static_cast<int>(std::min<int64_t>(kMaxBatches, fit));
}

}  // namespace

int trace_dispatch_limit(const TraceConfig& cfg, const Renderer& renderer) {
    const int64_t per_ray = std::max<int64_t>(1, cfg.depth) * renderer.records_per_piece() * kTraceLineSegBytes;
    return static_cast<int>(std::min<int64_t>(std::max<int64_t>(1, kTraceOutputBudgetBytes / per_ray), 1 << 30));
}

FrameTrace::FrameTrace(Renderer& renderer, const TraceConfig& cfg, int64_t total_rays)
    : renderer_(&renderer), cfg_(cfg) {
    cfg_.batch_size = std::min(std::max(1, cfg.batch_size), trace_dispatch_limit(cfg, renderer));
    per_submission_ = batches_per_submission(cfg_, renderer.records_per_piece());
    remaining_ = renderer.num_lights() > 0 ? std::max<int64_t>(0, total_rays) : 0; // nothing to trace without a light
}

void FrameTrace::step() {
    if (done())
        return;
    const int64_t full_batches = remaining_ / cfg_.batch_size;
    if (full_batches > 0) {
        const int n = (int)std::min<int64_t>(per_submission_, full_batches);
        renderer_->trace_and_draw_multi(cfg_, n);
        remaining_ -= (int64_t)n * cfg_.batch_size;
    } else {
        TraceConfig tail = cfg_;
        tail.batch_size = (int)remaining_;
        renderer_->trace_and_draw(tail);
        remaining_ = 0;
    }
    renderer_->finish();
}

struct RenderSession::Impl {
    HeadlessGL gl;
    Renderer renderer;
    int width;
    int height;
    bool has_current_frame = false;
    std::optional<Shot> previous;

    void invalidate() {
        has_current_frame = false;
        previous.reset();
    }
};

RenderSession::RenderSession(int width, int height, Profiling profiling) : impl_(std::make_unique<Impl>()) {
    if (width < 1 || height < 1)
        throw std::runtime_error("RenderSession: width and height must be >= 1");

    impl_->width = width;
    impl_->height = height;

    if (!impl_->gl.init())
        throw std::runtime_error("RenderSession: failed to initialize EGL context");

    if (!impl_->renderer.init())
        throw std::runtime_error("RenderSession: the renderer could not be set up: OpenGL 4.3 is required");
    impl_->renderer.set_clip_to_view(true);
    impl_->renderer.set_profiling(profiling);
    impl_->renderer.resize(width, height);
}

RenderSession::~RenderSession() { close(); }

namespace {

// What means nothing is refused with what is wrong, not rendered as something else.
void refuse_faulty(const Scene& scene) {
    if (const std::string fault = scene_fault(scene); !fault.empty())
        throw std::invalid_argument("RenderSession: " + fault);
}

void refuse_faulty(const Look& look) {
    if (const std::string fault = look_fault(look); !fault.empty())
        throw std::invalid_argument("RenderSession: look: " + fault);
}

Bounds shot_bounds(const Shot& shot) {
    if (auto why = framing_fault(shot.camera, shot.canvas); !why.empty())
        throw std::invalid_argument("RenderSession: " + why);
    return shot.camera.resolve(shot.canvas.aspect(), compute_bounds(shot.scene));
}

void refuse_faulty(const TraceConfig& trace, int64_t rays) {
    if (auto why = trace_fault(trace, rays); !why.empty())
        throw std::invalid_argument("RenderSession: " + why);
}

} // namespace

RenderSession::RenderSession(RenderSession&&) noexcept = default;
RenderSession& RenderSession::operator=(RenderSession&& other) noexcept {
    if (this != &other) {
        close(); // destroy our renderer in its own context, even when other's is current
        impl_ = std::move(other.impl_);
    }
    return *this;
}

RenderResult RenderSession::render_shot(const Shot& shot, int frame) {
    use();
    const Bounds bounds = shot_bounds(shot);

    // Resize if canvas dimensions changed
    if (shot.canvas.width != impl_->width || shot.canvas.height != impl_->height)
        resize(shot.canvas.width, shot.canvas.height);

    TraceConfig tcfg = shot.trace.to_trace_config(frame);
    int64_t total_rays = shot.trace.rays;

    return render_frame(shot.scene, bounds, tcfg, shot.look, total_rays);
}

RenderResult RenderSession::render_animation_frame(Shot shot, int frame) {
    const bool deterministic = shot.trace.seed_mode == SeedMode::Deterministic;
    if (deterministic && impl_ && impl_->previous) {
        const Shot& prev = *impl_->previous;
        if (prev.trace == shot.trace && prev.canvas == shot.canvas &&
            prev.camera == shot.camera && prev.scene == shot.scene)
            return postprocess(shot.look);
    }

    auto result = render_shot(shot, frame);
    if (deterministic) impl_->previous = std::move(shot);
    return result;
}

RenderResult RenderSession::render_frame(const Scene& scene, const Bounds& bounds,
                                          const TraceConfig& trace_cfg, const Look& look,
                                          int64_t total_rays) {
    refuse_faulty(scene);
    refuse_faulty(look);
    refuse_faulty(trace_cfg, total_rays);
    use();

    auto t0 = std::chrono::steady_clock::now();
    auto& r = impl_->renderer;
    impl_->invalidate();

    r.upload_scene(scene, bounds);
    r.upload_fills(scene, bounds, trace_cfg.intensity);
    r.clear();

    for (FrameTrace frame(r, trace_cfg, total_rays); !frame.done();)
        frame.step();

    RenderResult result = develop_result(look, t0);
    impl_->has_current_frame = true;
    return result;
}

RenderResult RenderSession::postprocess(const Look& look) {
    refuse_faulty(look);
    use();
    if (!impl_->has_current_frame)
        throw std::runtime_error("RenderSession: no frame has been rendered for postprocess replay");

    auto t0 = std::chrono::steady_clock::now();
    return develop_result(look, t0);
}

RenderResult RenderSession::develop_result(const Look& look, std::chrono::steady_clock::time_point t0) {
    auto& r = impl_->renderer;

    RenderResult result;
    r.read_pixels(result.pixels, look);
    result.width = impl_->width;
    result.height = impl_->height;
    result.total_rays = r.total_rays();

    auto t1 = std::chrono::steady_clock::now();
    result.time_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    return result;
}

Measures RenderSession::measure(const MeasureRequest& request) {
    use();
    if (!impl_->has_current_frame)
        throw std::runtime_error("RenderSession: no frame has been rendered to measure");
    return impl_->renderer.measure(request);
}

std::vector<uint8_t> RenderSession::region(const Shot& shot, RegionOf kind, const std::string& name) {
    refuse_faulty(shot.scene);
    use();
    const Bounds bounds = shot_bounds(shot);
    bool found = false, closed = false;
    std::vector<uint8_t> mask =
        impl_->renderer.region(shot.scene, bounds, shot.canvas.width, shot.canvas.height, [&](const Shape& shape) {
            if ((kind == RegionOf::Shape ? shape_id(shape) : shape_material_id(shape)) != name) return false;
            found = true;
            closed = closed || shape_is_closed(shape);
            return true;
        });
    if (!found)
        throw std::invalid_argument("RenderSession: no shape has " +
                                    std::string(kind == RegionOf::Shape ? "the id '" : "the material '") + name + "'");
    if (!closed)
        throw std::invalid_argument("RenderSession: '" + name + "' is open and has no inside");
    return mask;
}

std::vector<float> RenderSession::read_light() {
    use();
    if (!impl_->has_current_frame)
        throw std::runtime_error("RenderSession: no frame has been rendered to read light from");
    std::vector<float> light;
    impl_->renderer.read_light(light);
    return light;
}

RenderProfile RenderSession::profile() {
    use();
    impl_->renderer.finish();
    return impl_->renderer.profile();
}

std::vector<float> RenderSession::trace_paths(const Shot& shot, int rays, int frame) {
    refuse_faulty(shot.scene);
    use();
    if (rays <= 0 || rays > 4'000'000)
        throw std::invalid_argument("RenderSession::trace_paths: rays must be between 1 and 4,000,000");
    TraceConfig cfg = shot.trace.to_trace_config(frame);
    cfg.batch_size = rays;
    refuse_faulty(cfg, rays);
    const Bounds bounds = shot_bounds(shot);
    auto& r = impl_->renderer;
    impl_->invalidate();
    r.upload_scene(shot.scene, bounds, shot.canvas);
    r.clear();
    std::vector<float> segments;
    if (r.num_lights() == 0)
        return segments;
    r.set_clip_to_view(false);
    try {
        r.trace(cfg);
        r.read_segments(segments);
    } catch (...) {
        r.set_clip_to_view(true);
        throw;
    }
    r.set_clip_to_view(true);
    return segments;
}

// Every call works in this session's own GL context, whichever was current before.
void RenderSession::use() const {
    if (!impl_)
        throw std::runtime_error("RenderSession: session is closed");
    if (!impl_->gl.make_current())
        throw std::runtime_error("RenderSession: cannot make its GL context current");
}

void RenderSession::close() {
    if (!impl_)
        return;

    impl_->gl.make_current();
    impl_->renderer.shutdown();
    impl_.reset();
}

void RenderSession::resize(int width, int height) {
    use();

    if (width == impl_->width && height == impl_->height)
        return;
    impl_->invalidate();
    // If the GPU refuses the size, the renderer is left with one pixel, and so is the session.
    impl_->width = impl_->height = 1;
    impl_->renderer.resize(width, height);
    impl_->width = width;
    impl_->height = height;
}

int RenderSession::width() const {
    use();
    return impl_->width;
}

int RenderSession::height() const {
    use();
    return impl_->height;
}

MeasureSession::MeasureSession() {
    if (!gl_.init())
        throw std::runtime_error("MeasureSession: failed to initialize EGL context");
    glewExperimental = GL_TRUE;
    if (glewContextInit() != GLEW_OK || !GLEW_VERSION_4_3)
        throw std::runtime_error("MeasureSession: OpenGL 4.3 is required");
    measurer_ = std::make_unique<Measurer>();
    gl_.release();
}

MeasureSession::~MeasureSession() {
    gl_.make_current();
    measurer_.reset();
}

Measures MeasureSession::measure(const Picture& picture, const MeasureRequest& request) {
    if (!gl_.make_current())
        throw std::runtime_error("MeasureSession: cannot make its GL context current");
    struct Release { // so that the next call may come from another thread
        HeadlessGL& gl;
        ~Release() { gl.release(); }
    } const release{gl_};
    return measurer_->measure(picture, request);
}
