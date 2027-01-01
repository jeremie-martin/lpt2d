#include "preview.h"

#include "objects.h"
#include "scene_ops.h"

#include <GL/glew.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace {

// A step is sized to take about this long, so that the window stays responsive.
constexpr double kStepMs = 25.0;
// The first step of a frame is shorter: while something is dragged, every frame is a first step.
constexpr double kFirstStepMs = 8.0;
// The image is refreshed (line space gathered, look applied) when this much
// time has passed, or four times what a refresh costs if that is longer, so
// that refreshing takes a fifth of the time at most.
constexpr double kRefreshSeconds = 0.1;
constexpr double kMeasureSeconds = 0.25;
// Changes closer together than this are one gesture; it is over when none has come for as long.
constexpr double kChangingSeconds = 0.35;
constexpr int64_t kCoarsePixels = 600'000;
// Measuring the lights' shares: rays per light, and the longer side of the raster.
constexpr int64_t kShareRays = 400'000;
constexpr float kSharePixels = 320.0f;
// What a suggested exposure makes of the light that 1% of the image is brighter than.
constexpr float kBrightAs = 1.5f;

float luminance_of(const float* rgb) { return 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2]; }

double now_seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

Preview::~Preview() {
    // The GL objects go with the context; Renderer's destructor releases its own.
    if (shown_.texture) glDeleteTextures(1, &shown_.texture);
    if (copy_fbo_[0]) glDeleteFramebuffers(2, copy_fbo_);
}

void Preview::restart(const Shot& shot, const Scene& scene, int frame, const std::optional<FreeView>& view, int divisor) {
    stale_ = true;
    // What is asked for, also when it is refused: asked for again it is no change, for which a coarser frame would do.
    scene_ = scene;
    free_ = view.has_value();
    camera_ = view ? view->bounds : camera_bounds(shot);
    view_ = view ? view->bounds : frame_bounds(shot);
    trace_ = shot.trace.to_trace_config(frame);
    aspect_ = shot.canvas.aspect();
    full_width_ = view ? view->width : shot.canvas.width;
    full_height_ = view ? view->height : shot.canvas.height;
    const int width = std::max(1, full_width_ / divisor), height = std::max(1, full_height_ / divisor);
    if (!ready_) {
        if (!renderer_.init()) {
            renderer_.shutdown();
            throw std::runtime_error("Preview: the renderer could not be set up (OpenGL 4.3 is required)");
        }
        renderer_.set_clip_to_view(true);
        ready_ = true;
    }
    // A size the GPU cannot hold is refused once, and then from memory: asking again is an
    // allocation of gigabytes that fails, every time the window is drawn.
    const bool denoise = shot.trace.denoise;
    if (refused_ && refused_->width == width && refused_->height == height && (denoise || !refused_->denoise))
        throw std::runtime_error(refused_->why);
    bool only_denoised = false; // it is the denoiser that does not fit
    try {
        renderer_.resize(width, height);
        if (denoise) {
            try {
                renderer_.hold_denoiser();
            } catch (const std::runtime_error&) {
                only_denoised = true;
                renderer_.resize(1, 1);
                throw;
            }
        }
    } catch (const std::runtime_error& e) {
        refused_ = Refused{width, height, only_denoised, e.what()};
        width_ = height_ = 1; // what the renderer is left with
        throw;
    }
    refused_.reset();
    width_ = width;
    height_ = height;

    renderer_.upload_scene(scene_, camera_);
    renderer_.upload_fills(scene_, camera_, trace_);
    renderer_.clear();
    trace_seconds_ = 0.0;
    shown_rays_ = -1;
    stale_ = false;
}

void Preview::update(const Shot& shot, const Scene& scene, int frame, const PreviewOptions& options,
                     const std::optional<FreeView>& view) {
    if (final_) {
        const double t0 = now_seconds();
        final_->trace.step();
        trace_seconds_ += now_seconds() - t0;
        if (final_->trace.done()) {
            renderer_.read_pixels(final_pixels_, look_);
            final_.reset();
            shown_look_ = look_;
            shown_rays_ = rays();
            show();
        }
        return;
    }

    const TraceConfig trace = shot.trace.to_trace_config(frame);
    const bool same_view = free_ == view.has_value() &&
                           (view ? camera_ == view->bounds : camera_ == camera_bounds(shot) && aspect_ == shot.canvas.aspect());
    const bool same_content = same_view && trace.depth == trace_.depth && trace.intensity == trace_.intensity &&
                              trace.seed_mode == trace_.seed_mode && trace.frame == trace_.frame &&
                              trace.denoise == trace_.denoise && scene == scene_;
    const double now = now_seconds();
    if (!same_content) {
        changing_ = options.coarse_while_changing && now - changed_at_ < kChangingSeconds;
        changed_at_ = now;
    } else if (now - changed_at_ >= kChangingSeconds) {
        changing_ = false;
    }
    const int full_width = view ? view->width : shot.canvas.width, full_height = view ? view->height : shot.canvas.height;
    int divisor = std::clamp(options.divisor, 1, 16);
    requested_ = {std::max(1, full_width / divisor), std::max(1, full_height / divisor)};
    while (changing_ && divisor < 16 && (int64_t)(full_width / divisor) * (full_height / divisor) > kCoarsePixels)
        divisor *= 2;

    const bool same_frame = ready_ && !stale_ && same_content && width_ == std::max(1, full_width / divisor) &&
                            height_ == std::max(1, full_height / divisor) && rays() <= shot.trace.rays;
    const bool first = !same_frame;
    if (first) restart(shot, scene, frame, view, divisor);
    target_rays_ = shot.trace.rays;
    look_ = options.tried_look.value_or(shot.look);
    aspect_ = shot.canvas.aspect();
    frame_ = frame_bounds(shot);

    const bool traced = !options.paused && rays() < target_rays_ && renderer_.num_lights() > 0;
    if (traced) trace_step(first);

    const bool look_changed = !(look_ == shown_look_) || (look_.glow > 0.0f && frame_height() != shown_frame_height_);
    const bool due = now_seconds() - refreshed_at_ >= std::max(kRefreshSeconds, 4e-3 * refresh_ms_);
    if (first || look_changed || (shown_rays_ != rays() && (due || !traced || rays() >= target_rays_))) refresh();
}

void Preview::trace_step(bool first) {
    const int64_t wanted = (int64_t)(rays_per_ms_ * (first ? kFirstStepMs : kStepMs));
    const int64_t step = std::min({renderer_.most_rays(trace_.depth), target_rays_ - rays(), std::max<int64_t>(500, wanted)});
    const double t0 = now_seconds();
    renderer_.trace_and_draw(trace_, step);
    renderer_.finish();
    const double step_ms = (now_seconds() - t0) * 1e3;
    trace_seconds_ += step_ms * 1e-3;
    // Follow the measured speed, half way at a time: it changes with the scene and the view.
    rays_per_ms_ = 0.5 * rays_per_ms_ + 0.5 * (double)step / std::max(step_ms, 0.05);
}

float Preview::frame_height() const {
    if (!free_) return (float)height_;
    return (float)height_ * (frame_.max.y - frame_.min.y) / (view_.max.y - view_.min.y);
}

void Preview::refresh() {
    const double t0 = now_seconds();
    if (!renderer_.settle()) return; // the image starts again; what is shown stays until then
    shown_look_ = look_;
    shown_frame_height_ = frame_height();
    shown_rays_ = rays();
    renderer_.update_display(shown_look_, shown_frame_height_);
    show();
    renderer_.finish();
    refreshed_at_ = now_seconds();
    refresh_ms_ = (refreshed_at_ - t0) * 1e3;
}

// The renderer's display texture belongs to it and is rewritten in place. The
// window draws a copy, which can be mip-mapped (the frame is usually shown
// smaller than it is) and kept while the next frame starts.
void Preview::show() {
    Image& image = shown_;
    if (!copy_fbo_[0]) glGenFramebuffers(2, copy_fbo_);
    if (!image.texture || image.width != width_ || image.height != height_) {
        if (image.texture) glDeleteTextures(1, &image.texture);
        glGenTextures(1, &image.texture);
        glBindTexture(GL_TEXTURE_2D, image.texture);
        int levels = 1;
        for (int size = std::max(width_, height_); size > 1; size /= 2) ++levels;
        glTexStorage2D(GL_TEXTURE_2D, levels, GL_RGB8, width_, height_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    image = {image.texture, width_, height_, view_, free_, width_ < full_width_};
    glBindFramebuffer(GL_READ_FRAMEBUFFER, copy_fbo_[0]);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, renderer_.display_texture(), 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy_fbo_[1]);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image.texture, 0);
    glBlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, image.texture);
    // Enlarged, the frame's pixels are shown as they are: they are the export's. A free view's are nobody's.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, free_ ? GL_LINEAR : GL_NEAREST);
    glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);

    ++shown_number_;
}

std::vector<uint8_t> Preview::pixels() const {
    if (!texture()) return {};
    // Its rows come as the canvas's do: the bottom of the image first.
    const size_t row = (size_t)width() * 3, rows = (size_t)height();
    std::vector<uint8_t> stored(row * rows), out(row * rows);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glBindTexture(GL_TEXTURE_2D, texture());
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGB, GL_UNSIGNED_BYTE, stored.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    for (size_t y = 0; y < rows; ++y) std::copy_n(&stored[(rows - 1 - y) * row], row, &out[y * row]);
    return out;
}

const Measures& Preview::measures(bool whole) {
    if (!texture()) return measures_;
    const bool missing = whole && !measured_whole_ && shown_number_ > 0;
    if (missing || (measured_number_ != shown_number_ && now_seconds() - measured_at_ >= kMeasureSeconds)) {
        measures_ = measurer_.measure(shown_.texture, shown_.width, shown_.height, {.tone = true, .color = true, .detail = whole, .edges = whole});
        measured_whole_ = whole;
        measured_number_ = shown_number_;
        measured_at_ = now_seconds();
    }
    return measures_;
}

std::optional<float> Preview::suggested_exposure() {
    if (!ready_ || stale_) return {};
    std::vector<float> light;
    renderer_.read_light(light);
    if (light.empty()) return {};
    std::vector<float> luminance(light.size() / 3);
    for (size_t i = 0; i < luminance.size(); ++i) luminance[i] = luminance_of(&light[3 * i]);
    const auto p99 = luminance.begin() + (ptrdiff_t)((double)(luminance.size() - 1) * 0.99);
    std::nth_element(luminance.begin(), p99, luminance.end());
    if (!(*p99 > 0.0f)) return {};
    return std::round(10.0f * std::log2(kBrightAs / *p99)) / 10.0f;
}

// The mean luminance of the light `scene` puts in the shot's frame.
float Preview::mean_light(const Shot& shot, const Scene& scene, int frame) {
    renderer_.upload_scene(scene, camera_bounds(shot));
    renderer_.clear();
    const TraceConfig trace = shot.trace.to_trace_config(frame);
    for (FrameTrace steps(renderer_, trace, std::min<int64_t>(shot.trace.rays, kShareRays)); !steps.done();) steps.step();
    std::vector<float> light;
    renderer_.read_light(light);
    double sum = 0.0;
    for (size_t i = 0; i + 2 < light.size(); i += 3) sum += luminance_of(&light[i]);
    return light.empty() ? 0.0f : (float)(sum / (double)(light.size() / 3));
}

std::vector<LightShare> Preview::light_shares(const Shot& shot, int frame) {
    if (!ready_ || final_) return {};
    // A raster of the canvas's shape, small: the mean of the light does not depend on the pixels it is seen through.
    const float shrink = std::min(1.0f, kSharePixels / (float)std::max(shot.canvas.width, shot.canvas.height));
    stale_ = true;
    renderer_.resize(std::max(1, (int)(shot.canvas.width * shrink)), std::max(1, (int)(shot.canvas.height * shrink)));

    // Light adds up: what each gives alone is what it gives with the others.
    std::vector<LightShare> shares;
    float all = 0.0f;
    for (const Source& source : sources(shot.scene)) {
        shares.push_back({source, mean_light(shot, visible_scene(shot.scene, {{}, source}), frame)});
        all += shares.back().share;
    }
    if (!(all > 0.0f)) return {};
    for (LightShare& s : shares) s.share /= all;
    std::stable_sort(shares.begin(), shares.end(), [](const LightShare& a, const LightShare& b) { return a.share > b.share; });
    return shares;
}

void Preview::render_final(const Shot& shot, int frame) {
    refused_.reset(); // asked for by hand, once: there may be room by now
    restart(shot, shot.scene, frame, {}, 1);
    target_rays_ = shot.trace.rays;
    look_ = shot.look;
    final_pixels_.clear();
    final_.emplace(Final{FrameTrace(renderer_, trace_, target_rays_), target_rays_});
    if (final_->trace.done()) { // nothing to trace: the frame is its background
        renderer_.read_pixels(final_pixels_, look_);
        final_.reset();
        show();
    }
}

float Preview::final_progress() const {
    if (!final_ || final_->rays <= 0) return 1.0f;
    return 1.0f - (float)((double)final_->trace.remaining() / (double)final_->rays);
}

std::vector<uint8_t> Preview::take_final() {
    return final_ ? std::vector<uint8_t>{} : std::move(final_pixels_);
}

void Preview::invalidate() {
    if (const unsigned image = take_texture()) glDeleteTextures(1, &image);
}

unsigned Preview::take_texture() {
    stale_ = true;
    measures_ = {};
    measured_at_ = 0;
    return std::exchange(shown_, {}).texture;
}

void Reference::clear() {
    rendering_.reset();
    if (texture_) glDeleteTextures(1, &texture_);
    texture_ = 0;
}

void Reference::select(Shot shot) {
    if (!(shot == shot_)) clear();
    shot_ = std::move(shot);
}

void Reference::step(Canvas size, int frame, std::optional<Bounds> free_bounds) {
    std::optional<FreeView> view;
    if (free_bounds) view = FreeView{*free_bounds, size.width, size.height};
    else {
        const float aspect = shot_.canvas.aspect();
        if (aspect > size.aspect()) size.height = std::max(1, (int)std::round(size.width / aspect));
        else size.width = std::max(1, (int)std::round(size.height * aspect));
    }
    if (size != raster_ || frame != frame_ || view != view_) clear();
    if (complete()) return;
    if (!rendering_) {
        raster_ = size;
        frame_ = frame;
        view_ = view;
        rendering_.emplace();
        scaled_ = shot_;
        // Resolve the authored camera before changing the raster.
        if (!view) {
            scaled_.camera = {};
            scaled_.camera.bounds = camera_bounds(shot_);
            scaled_.canvas = raster_;
        }
    }
    rendering_->update(scaled_, scaled_.scene, frame, {.coarse_while_changing = false}, view_);
    if (rendering_->complete()) {
        texture_ = rendering_->take_texture();
        rendering_.reset();
    }
}

float Reference::progress() const {
    if (complete()) return 1.0f;
    if (!rendering_ || rendering_->rays_of_frame() <= 0) return 0.0f;
    return (float)((double)rendering_->rays() / (double)rendering_->rays_of_frame());
}
