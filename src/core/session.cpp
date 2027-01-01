#include "session.h"

#include "geometry.h"
#include "headless.h"
#include "light_layers.h"
#include "renderer.h"
#include "scene.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

FrameTrace::FrameTrace(Renderer& renderer, const TraceConfig& cfg, int64_t total_rays)
    : renderer_(&renderer), cfg_(cfg), total_(renderer.num_lights() > 0 ? total_rays : 0), remaining_(total_) {}

void FrameTrace::step() {
    if (done())
        return;
    // Batches traced and accumulated per GPU submission. Each submission is
    // waited for, so this bounds how long one runs: the kernel cancels work that
    // holds the GPU for too long (20 s on Intel), which used to return an empty
    // frame without an error. most_rays accounts for worst-case traversal
    // as well as storage. Neither limit depends on timing.
    constexpr int64_t kMaxBatches = 16;
    const int64_t most = renderer_->most_rays(cfg_.depth);
    const int64_t batch = std::min<int64_t>(cfg_.batch_size, most);
    const int64_t per_submission = batch * std::min(kMaxBatches, most / batch);
    const int64_t rays = remaining_ < batch ? remaining_ : std::min(per_submission, remaining_ - remaining_ % batch);
    renderer_->trace_and_draw(cfg_, rays);
    renderer_->finish();
    remaining_ -= rays;
    if (remaining_ == 0 && !renderer_->settle()) remaining_ = total_; // once more, with more room
}

struct RenderSession::Impl {
    explicit Impl(Sampling sampling) : renderer(sampling) {}

    HeadlessGL gl;
    Renderer renderer;
    std::unique_ptr<LightLayers> layers;
    int64_t traced_rays = 0;
    int frame = 0;
    bool has_current_frame = false;
    std::chrono::steady_clock::time_point started; // of the last frame, once there is room for it
    std::optional<Look> undeveloped; // the look of a frame that has light and no picture yet
    std::optional<Shot> previous;

    void invalidate() {
        has_current_frame = false;
        previous.reset();
        undeveloped.reset();
    }
};

RenderSession::RenderSession(int width, int height, Profiling profiling, Sampling sampling)
    : impl_(std::make_unique<Impl>(sampling)) {
    if (width < 1 || height < 1)
        throw std::runtime_error("RenderSession: width and height must be >= 1");

    if (!impl_->gl.init())
        throw std::runtime_error("RenderSession: failed to initialize EGL context");

    if (!impl_->renderer.init())
        throw std::runtime_error("RenderSession: the renderer could not be set up: OpenGL 4.3 is required");
    impl_->renderer.set_profiling(profiling);
    impl_->renderer.resize(width, height);
}

RenderSession::RenderSession(int width, int height, Profiling profiling, const SamplingPlan& plan)
    : RenderSession(width, height, profiling, Sampling::Weighted) {
    if (plan.pilot_rays()) impl_->layers = std::make_unique<LightLayers>(plan);
}

RenderSession::RenderSession(int width, int height, Profiling profiling, const ears::Policy& plan)
    : RenderSession(width, height, profiling, Sampling::Weighted) {
    impl_->renderer.set_ears(plan);
}

RenderSession::~RenderSession() { close(); }

namespace {

// What means nothing is refused with what is wrong, not rendered as something else.
void refuse_scene_fault(const std::string& fault) {
    if (!fault.empty()) throw std::invalid_argument("RenderSession: " + fault);
}

void refuse_faulty(const Look& look) {
    if (const std::string fault = look_fault(look); !fault.empty())
        throw std::invalid_argument("RenderSession: look: " + fault);
}

Bounds shot_bounds(const Shot& shot) {
    if (auto why = framing_fault(shot.camera, shot.canvas); !why.empty())
        throw std::invalid_argument("RenderSession: " + why);
    const Bounds view = camera_bounds(shot);
    if (auto why = view_fault(view); !why.empty())
        throw std::invalid_argument("RenderSession: what the image shows " + why);
    return view;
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

SamplingPlan SamplingPlan::measure(const Shot& shot, int64_t rays, int max_lamps) {
    if (max_lamps < 1) throw std::invalid_argument("max_lamps must be positive");
    if (rays < 1) throw std::invalid_argument("pilot rays must be positive");
    refuse_scene_fault(scene_fault(shot.scene));
    const Bounds bounds = shot_bounds(shot);
    TraceConfig cfg = shot.trace.to_trace_config(0);
    refuse_faulty(cfg, rays);
    // The allocation needs a double error raster per measured layer
    // until the brightness of all the layers is known. Fit their shared
    // resolution to 64 MiB, including the layer for the remaining emitters.
    size_t lit = 0;
    for_each_light(shot.scene, [&](const Light& light) {
        if (std::visit([](const auto& lamp) { return lamp.intensity > 0; }, light)) ++lit;
    });
    const size_t layers = std::min(lit, size_t(max_lamps)) + 1;
    constexpr size_t pixels = (64u << 20) / sizeof(double);
    const int side = std::clamp(int(std::sqrt(double(pixels / layers))), 1, 512);
    const double scale = double(side) / std::max({side, shot.canvas.width, shot.canvas.height});
    const int width = std::max(1, (int)std::round(shot.canvas.width * scale));
    const int height = std::max(1, (int)std::round(shot.canvas.height * scale));
    RenderSession pilot(width, height, Profiling::Off, Sampling::Weighted);
    auto& r = pilot.impl_->renderer;
    r.upload_scene(shot.scene, bounds, shot.canvas, ray_grid(rays));
    return LightLayers::measure(r, shot, cfg, rays, max_lamps);
}

ears::Policy RenderSession::train_ears(const Shot& shot, int rays, Continuation method, uint32_t seed) {
    if (rays < 1) throw std::invalid_argument("EARS pilot rays must be positive");
    const auto* rate = std::get_if<float>(&method);
    if (rate && (!std::isfinite(*rate) || *rate < 1))
        throw std::invalid_argument("a fixed continuation rate must be finite and at least one");
    refuse_scene_fault(scene_fault(shot.scene));
    const Bounds bounds = shot_bounds(shot);
    const auto cfg = shot.trace.to_trace_config(0);
    refuse_faulty(cfg, shot.trace.rays);
    use();
    if (impl_->layers) throw std::invalid_argument("EARS cannot be combined with a light allocation plan");
    impl_->invalidate();
    auto& r = impl_->renderer;
    const auto pilot = r.trace_pilot(shot, bounds, cfg, rays, seed);
    ears::Policy plan;
    if (rate) {
        plan.mode = ears::Mode::Roulette;
        plan.rates.fill({*rate, 0});
        plan = pilot.evaluate(plan);
    } else {
        const auto mode = std::get<ears::Mode>(method);
        if (mode == ears::Mode::Full || mode == ears::Mode::Weighted) {
            plan = pilot.evaluate(plan);
            plan.mode = mode; // batch-only control keeps ordinary roulette
        } else {
            plan = pilot.fit(mode == ears::Mode::Split);
        }
    }
    r.set_ears(plan);
    return plan;
}

void RenderSession::clear_ears() {
    use();
    impl_->invalidate();
    impl_->renderer.clear_ears();
}

RenderResult RenderSession::render_shot(const Shot& shot, int frame) {
    trace_frame(shot, frame, Update::Scene, {.shown = true});
    return develop_result(shot.look, impl_->started);
}

void RenderSession::trace_shot(const Shot& shot, int frame) {
    trace_frame(shot, frame, Update::Scene, {});
}

void RenderSession::trace_frame(const Shot& shot, int frame, Update update, Purpose purpose) {
    if (update == Update::Scene) refuse_scene_fault(scene_fault(shot.scene));
    if (update == Update::Lighting) refuse_scene_fault(lighting_fault(shot.scene));
    use();
    const Bounds bounds = shot_bounds(shot);

    refuse_faulty(shot.look);
    const TraceConfig trace = shot.trace.to_trace_config(frame);
    refuse_faulty(trace, shot.trace.rays);

    auto& r = impl_->renderer;
    if (shot.canvas.width != r.width() || shot.canvas.height != r.height())
        resize(shot.canvas.width, shot.canvas.height);

    if (purpose.shown && trace.denoise) r.hold_denoiser();
    impl_->started = std::chrono::steady_clock::now();
    // An automatic camera can change its view when a lamp moves. Compare the
    // resolved bounds. The sources themselves are compared after placement.
    const auto& prev = impl_->previous;
    const bool reuse = update != Update::Scene && prev && prev->canvas == shot.canvas &&
                       r.view() == bounds && prev->trace.batch == shot.trace.batch &&
                       prev->trace.depth == shot.trace.depth && prev->trace.seed_mode == shot.trace.seed_mode &&
                       (trace.seed_mode == SeedMode::Deterministic || impl_->frame == frame);
    impl_->invalidate();

    std::optional<int64_t> fresh;
    if (update == Update::View) {
        r.reframe(bounds);
    } else if (update == Update::Lighting) {
        const bool same_paths = r.relight(shot.scene, bounds, trace);
        if (reuse && !impl_->layers && same_paths && r.total_rays() == shot.trace.rays) fresh = 0;
    } else {
        r.upload_scene(shot.scene, bounds, {}, ray_grid(shot.trace.rays));
        r.upload_fills(shot.scene, bounds, trace);
    }
    if (impl_->layers) fresh = impl_->layers->render(r, shot, trace, purpose.animation, reuse);
    if (!fresh) {
        r.clear();
        for (FrameTrace steps(r, trace, shot.trace.rays); !steps.done();)
            steps.step();
    }

    impl_->traced_rays = fresh.value_or(r.total_rays());
    impl_->frame = frame;
    impl_->has_current_frame = true;
    impl_->undeveloped = shot.look;
}

// These have already passed scene_fault and determine both the traced
// geometry and the interiors. A group can contain both lamps and shapes.
static bool same_bodies(const Scene& a, const Scene& b) {
    return a.materials == b.materials && a.shapes == b.shapes &&
           std::equal(a.groups.begin(), a.groups.end(), b.groups.begin(), b.groups.end(),
                      [](const Group& x, const Group& y) {
                          return x.shapes == y.shapes && (x.shapes.empty() || x.transform == y.transform);
                      });
}

RenderResult RenderSession::render_animation_frame(Shot shot, int frame) {
    Update update = Update::Scene;
    if (impl_ && impl_->previous && ray_grid(impl_->previous->trace.rays) == ray_grid(shot.trace.rays)) {
        const Shot& prev = *impl_->previous;
        if (prev.canvas == shot.canvas && prev.scene == shot.scene) {
            if (shot.trace.seed_mode == SeedMode::Deterministic &&
                prev.trace == shot.trace && prev.camera == shot.camera)
                return postprocess(shot.look);
            // The sky encloses the view. Emissive interiors bake in intensity.
            update = shot.scene.sky.intensity == 0 && prev.trace.intensity == shot.trace.intensity && prev.trace.denoise == shot.trace.denoise
                         ? Update::View : Update::Lighting;
        } else if (same_bodies(prev.scene, shot.scene)) {
            update = Update::Lighting;
        }
    }

    trace_frame(shot, frame, update, {.shown = true, .animation = true});
    auto result = develop_result(shot.look, impl_->started);
    impl_->previous = std::move(shot);
    return result;
}

RayEstimate RenderSession::estimate_rays(Shot shot, double rgb_noise, int64_t pilot_rays) {
    if (!(rgb_noise > 0) || !std::isfinite(rgb_noise))
        throw std::invalid_argument("rgb_noise must be positive and finite");
    if (pilot_rays < 1 || pilot_rays > kMostRays)
        throw std::invalid_argument("pilot_rays must be between 1 and 2^32");
    const int64_t limit = shot.trace.rays;
    refuse_faulty(shot.trace.to_trace_config(), limit);
    if (limit == 0) throw std::invalid_argument("estimating a ray budget needs a positive trace.rays");

    // Use frame numbers outside the usual timeline. A pilot has its own
    // scramble even when production locks the same seed across a whole film.
    const int64_t probe = std::min(pilot_rays, limit);
    shot.trace.rays = probe;
    shot.trace.seed_mode = SeedMode::Decorrelated;
    shot.trace.denoise = false; // what it leaves no longer falls as 1/sqrt(N)
    auto a = render_animation_frame(shot, -2);
    auto b = render_animation_frame(std::move(shot), -1);
    std::array<int64_t, 256> differences{};
    for (size_t i = 0; i < a.pixels.size(); ++i)
        ++differences[std::abs(int(a.pixels[i]) - int(b.pixels[i]))];

    // Differences contract approximately as 1/sqrt(N). RGB8 has a one-code
    // step. With a uniformly placed rounding boundary a difference of k+f
    // codes rounds to k or k+1, so its expected square is (k+f)^2 + f(1-f).
    // The piecewise linear interpolation is monotone in the ray count.
    const auto noise = [&](int64_t rays) {
        const double scale = std::sqrt(double(probe) / rays);
        double sum = 0.0;
        for (size_t i = 1; i < differences.size(); ++i) {
            const double d = i * scale;
            const double f = d - std::floor(d);
            sum += differences[i] * (d * d + f * (1.0 - f));
        }
        // The difference between independent images has twice the variance.
        return std::sqrt(0.5 * sum / a.pixels.size());
    };
    int64_t low = probe, high = limit;
    while (low < high) {
        const int64_t mid = (low + high) / 2;
        if (noise(mid) <= 0.9 * rgb_noise) // leave 10% for uncertainty in the extrapolation
            high = mid;
        else
            low = mid + 1;
    }
    return {low, a.traced_rays + b.traced_rays, noise(probe), noise(low)};
}

RenderResult RenderSession::postprocess(const Look& look) {
    refuse_faulty(look);
    use();
    if (!impl_->has_current_frame)
        throw std::runtime_error("RenderSession: no frame has been rendered for postprocess replay");

    auto t0 = std::chrono::steady_clock::now();
    impl_->traced_rays = 0;
    return develop_result(look, t0);
}

RenderResult RenderSession::develop_result(const Look& look, std::chrono::steady_clock::time_point t0) {
    auto& r = impl_->renderer;

    RenderResult result;
    r.read_pixels(result.pixels, look);
    impl_->undeveloped.reset(); // only now: a picture that failed is not there to be measured
    result.width = r.width();
    result.height = r.height();
    result.total_rays = r.total_rays();
    result.traced_rays = impl_->traced_rays;

    auto t1 = std::chrono::steady_clock::now();
    result.time_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    return result;
}

Measures RenderSession::measure(const MeasureRequest& request) {
    use();
    if (!impl_->has_current_frame)
        throw std::runtime_error("RenderSession: no frame has been rendered to measure");
    if (impl_->undeveloped) {
        impl_->renderer.update_display(*impl_->undeveloped);
        impl_->undeveloped.reset();
    }
    return impl_->renderer.measure(request);
}

std::vector<uint8_t> RenderSession::region(const Shot& shot, RegionOf kind, const std::string& name) {
    refuse_scene_fault(scene_fault(shot.scene));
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

std::vector<float> RenderSession::read_light(std::optional<float> exposure) {
    if (exposure) {
        Look look;
        look.exposure = *exposure;
        refuse_faulty(look);
    }
    use();
    if (!impl_->has_current_frame)
        throw std::runtime_error("RenderSession: no frame has been rendered to read light from");
    std::vector<float> light;
    impl_->renderer.read_light(light, exposure);
    return light;
}

RenderSession::DenoiserInput RenderSession::denoiser_input() {
    use();
    if (!impl_->has_current_frame)
        throw std::runtime_error("RenderSession: no frame has been rendered to denoise");
    DenoiserInput input;
    impl_->renderer.read_denoiser_input(input.bodies, input.a_ray);
    return input;
}

RenderProfile RenderSession::profile() {
    use();
    impl_->renderer.finish();
    return impl_->renderer.profile();
}

std::vector<float> RenderSession::trace_paths(const Shot& shot, int rays, int frame, size_t max_bytes) {
    refuse_scene_fault(scene_fault(shot.scene));
    use();
    if (rays <= 0 || rays > 4'000'000)
        throw std::invalid_argument("RenderSession::trace_paths: rays must be between 1 and 4,000,000");
    if (max_bytes < segment_bytes(SegmentFormat::Paths))
        throw std::invalid_argument("trace_paths: max_bytes must hold at least one path record (48 bytes)");
    const TraceConfig cfg = shot.trace.to_trace_config(frame);
    refuse_faulty(cfg, rays);
    const Bounds bounds = shot_bounds(shot);
    auto& r = impl_->renderer;
    impl_->invalidate();
    r.upload_scene(shot.scene, bounds, shot.canvas, ray_grid(rays), Renderer::Output::Paths);
    if (r.num_lights() == 0) return {};
    Renderer::Paths segments;
    segments.max_bytes = max_bytes;
    if (!impl_->layers || !impl_->layers->paths(r, shot, cfg, rays, segments))
        r.append_paths(cfg, rays, segments);
    return std::move(segments.rows);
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
    impl_->layers.reset();
    impl_->renderer.shutdown();
    impl_.reset();
}

void RenderSession::resize(int width, int height) {
    use();

    auto& r = impl_->renderer;
    if (width == r.width() && height == r.height())
        return;
    impl_->invalidate();
    if (impl_->layers) impl_->layers->release();
    r.resize(width, height);
}

int RenderSession::width() const {
    use();
    return impl_->renderer.width();
}

int RenderSession::height() const {
    use();
    return impl_->renderer.height();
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
