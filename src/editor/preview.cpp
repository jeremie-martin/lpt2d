#include "preview.h"

#include "objects.h"
#include "scene_ops.h"

#include <GL/glew.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace {

// A step is sized to take about this long, so that the window stays responsive.
constexpr double kStepMs = 25.0;
// The first step of a frame is shorter: while something is dragged, every frame is a first step.
constexpr double kFirstStepMs = 8.0;
// The image is refreshed (line space gathered, look applied) when this much
// time has passed, or four times what a refresh costs if that is longer, so
// that refreshing takes a fifth of the time at most.
constexpr double kRefreshSeconds = 0.1;
constexpr double kAnalysisSeconds = 0.25;
// Changes closer together than this are one gesture; it is over when none has come for as long.
constexpr double kChangingSeconds = 0.35;
constexpr int64_t kCoarsePixels = 600'000;
// Measuring the lights' shares: rays per light, and the longer side of the raster.
constexpr int64_t kShareRays = 400'000;
constexpr float kSharePixels = 320.0f;

double now_seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

Preview::~Preview() {
    // The GL objects go with the context; Renderer's destructor releases its own.
    for (Image* image : {&shown_, &held_})
        if (image->texture) glDeleteTextures(1, &image->texture);
    if (copy_fbo_[0]) glDeleteFramebuffers(2, copy_fbo_);
}

void Preview::restart(const Shot& shot, const Scene& scene, int frame, const std::optional<FreeView>& view, int divisor) {
    full_width_ = view ? view->width : shot.canvas.width;
    full_height_ = view ? view->height : shot.canvas.height;
    const int width = std::max(1, full_width_ / divisor), height = std::max(1, full_height_ / divisor);
    if (!ready_) {
        if (!renderer_.init())
            throw std::runtime_error("Preview: the renderer could not be set up (OpenGL 4.3 is required)");
        renderer_.set_clip_to_view(true);
        ready_ = true;
    }
    // A size the GPU cannot hold is refused once, and then from memory: asking again is an
    // allocation of gigabytes that fails, every time the window is drawn.
    if (refused_ && refused_->width == width && refused_->height == height)
        throw std::runtime_error(refused_->why);
    try {
        renderer_.resize(width, height);
    } catch (const std::runtime_error& e) {
        refused_ = Refused{width, height, e.what()};
        width_ = height_ = 1; // what the renderer is left with
        throw;
    }
    refused_.reset();
    width_ = width;
    height_ = height;
    scene_ = scene;
    free_ = view.has_value();
    camera_ = view ? view->bounds : camera_bounds(shot);
    image_bounds_ = view ? view->bounds : frame_bounds(shot);
    trace_ = shot.trace.to_trace_config(frame);
    aspect_ = shot.canvas.aspect();

    renderer_.upload_scene(scene_, camera_);
    renderer_.upload_fills(scene_, camera_);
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
            renderer_.read_pixels(final_pixels_, look_.to_post_process(), aspect_);
            final_.reset();
            shown_look_ = look_.to_post_process();
            shown_rays_ = rays();
            copy_display_to(shown_);
        }
        return;
    }

    const TraceConfig trace = shot.trace.to_trace_config(frame);
    const bool same_view = free_ == view.has_value() &&
                           (view ? camera_ == view->bounds : camera_ == camera_bounds(shot) && aspect_ == shot.canvas.aspect());
    const bool same_content = ready_ && !stale_ && same_view && trace.depth == trace_.depth && trace.intensity == trace_.intensity &&
                              trace.seed_mode == trace_.seed_mode && trace.frame == trace_.frame && scene == scene_;
    const double now = now_seconds();
    if (!same_content) {
        changing_ = options.coarse_while_changing && now - changed_at_ < kChangingSeconds;
        changed_at_ = now;
    } else if (now - changed_at_ >= kChangingSeconds) {
        changing_ = false;
    }
    const int full_width = view ? view->width : shot.canvas.width, full_height = view ? view->height : shot.canvas.height;
    int divisor = std::clamp(options.divisor, 1, 16);
    while (changing_ && divisor < 16 && (int64_t)(full_width / divisor) * (full_height / divisor) > kCoarsePixels)
        divisor *= 2;

    const bool same_frame = same_content && width_ == std::max(1, full_width / divisor) &&
                            height_ == std::max(1, full_height / divisor) && rays() <= shot.trace.rays;
    const bool first = !same_frame;
    if (first) restart(shot, scene, frame, view, divisor);
    target_rays_ = shot.trace.rays;
    look_ = shot.look;
    aspect_ = shot.canvas.aspect();
    frame_ = frame_bounds(shot);

    const bool traced = !options.paused && rays() < target_rays_ && renderer_.num_lights() > 0;
    if (traced) trace_step(first);

    const bool look_changed = !(look_now() == shown_look_) || (free_ && !(frame_ == shown_frame_));
    const bool due = now_seconds() - refreshed_at_ >= std::max(kRefreshSeconds, 4e-3 * refresh_ms_);
    if (first || look_changed || (shown_rays_ != rays() && (due || !traced || rays() >= target_rays_))) refresh();
}

void Preview::trace_step(bool first) {
    const int64_t wanted = (int64_t)(rays_per_ms_ * (first ? kFirstStepMs : kStepMs));
    TraceConfig step = trace_;
    step.batch_size = (int)std::clamp<int64_t>(wanted, 500, std::min<int64_t>(trace_dispatch_limit(trace_, renderer_),
                                                                             target_rays_ - rays()));
    const double t0 = now_seconds();
    renderer_.trace_and_draw(step);
    renderer_.finish();
    step_ms_ = (now_seconds() - t0) * 1e3;
    trace_seconds_ += step_ms_ * 1e-3;
    // Follow the measured speed, half way at a time: it changes with the scene and the view.
    rays_per_ms_ = 0.5 * rays_per_ms_ + 0.5 * step.batch_size / std::max(step_ms_, 0.05);
}

PostProcess Preview::look_now() const {
    PostProcess pp = look_.to_post_process();
    // Off shows what has accumulated, which grows with the rays traced. An
    // unfinished frame is shown as bright as the finished one will be: as
    // Fixed, by the reference that Off amounts to once every ray is in.
    if (pp.normalize == NormalizeMode::Off && rays() > 0 && rays() < target_rays_) {
        pp.normalize = NormalizeMode::Fixed;
        pp.normalize_ref = 1.0f / (float)target_rays_;
    }
    // The brightest pixel is the frame's, which a free view does not have: it
    // shows the light against what the frame last measured. Until the frame
    // has been rendered that way, it has only its own brightest pixel to go by.
    if (free_ && pp.normalize == NormalizeMode::Max && frame_reference_ > 0.0f) {
        pp.normalize = NormalizeMode::Fixed;
        pp.normalize_ref = frame_reference_;
    }
    return pp;
}

const VignetteFrame* Preview::frame_in_image() {
    if (!free_) return nullptr;
    // In the image's coordinates: 0 to 1 across and down from its top left corner.
    const Vec2 size = image_bounds_.max - image_bounds_.min, extent = frame_.max - frame_.min;
    const float left = (frame_.min.x - image_bounds_.min.x) / size.x, right = (frame_.max.x - image_bounds_.min.x) / size.x;
    const float top = (image_bounds_.max.y - frame_.max.y) / size.y, bottom = (image_bounds_.max.y - frame_.min.y) / size.y;
    frame_in_image_ = {{0.5f * (left + right), 0.5f * (top + bottom)}, {1.0f / (right - left), 1.0f / (bottom - top)}, extent.x / extent.y};
    return &frame_in_image_;
}

void Preview::refresh() {
    const double t0 = now_seconds();
    shown_look_ = look_now();
    shown_frame_ = frame_;
    shown_rays_ = rays();
    renderer_.update_display(shown_look_, aspect_, frame_in_image());
    if (!free_) frame_reference_ = shown_look_.normalize == NormalizeMode::Max && rays() > 0 ? renderer_.display_reference() : 0.0f;
    copy_display_to(shown_);
    renderer_.finish();
    refreshed_at_ = now_seconds();
    refresh_ms_ = (refreshed_at_ - t0) * 1e3;
}

// The renderer's display texture belongs to it and is rewritten in place. The
// window draws a copy, which can be mip-mapped (the frame is usually shown
// smaller than it is) and kept while the next frame starts.
void Preview::copy_display_to(Image& image) {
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
        image.width = width_;
        image.height = height_;
    }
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
}

std::vector<uint8_t> Preview::pixels() {
    std::vector<uint8_t> out;
    if (ready_) renderer_.read_pixels(out, shown_look_, aspect_, frame_in_image());
    return out;
}

const FrameAnalysis& Preview::analysis() {
    const bool stale = analysed_rays_ != shown_rays_ || !(analysed_look_ == shown_look_);
    if (ready_ && stale && now_seconds() - analysed_at_ >= kAnalysisSeconds) {
        analysis_ = renderer_.run_frame_analysis();
        analysed_rays_ = shown_rays_;
        analysed_look_ = shown_look_;
        analysed_at_ = now_seconds();
    }
    return analysis_;
}

float Preview::fixed_reference() {
    if (!ready_ || free_) return 0.0f;
    return renderer_.max_light();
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
    for (size_t i = 0; i + 2 < light.size(); i += 3) sum += 0.2126 * light[i] + 0.7152 * light[i + 1] + 0.0722 * light[i + 2];
    return light.empty() ? 0.0f : (float)(sum / (double)(light.size() / 3));
}

std::vector<LightShare> Preview::light_shares(const Shot& shot, int frame) {
    if (!ready_ || final_) return {};
    // A raster of the canvas's shape, small: the mean of the light does not depend on the pixels it is seen through.
    const float shrink = std::min(1.0f, kSharePixels / (float)std::max(shot.canvas.width, shot.canvas.height));
    renderer_.resize(std::max(1, (int)(shot.canvas.width * shrink)), std::max(1, (int)(shot.canvas.height * shrink)));
    stale_ = true;

    std::vector<LightShare> shares;
    Visibility only;
    float lights = 0.0f;
    for_each_placed(shot.scene, [](const ObjectRef&, const Traced&) {}, [&](const ObjectRef& ref, const Light&) {
        only.solo = ref;
        Scene alone = visible_scene(shot.scene, only);
        alone.sky.intensity = 0.0f;
        shares.push_back({ref, mean_light(shot, alone, frame)});
        lights += shares.back().share;
    });
    // Light adds up: what the lights do not account for comes from the sky and the surfaces that shine.
    const bool surfaces = shot.scene.sky.intensity > 0.0f ||
                          std::any_of(shot.scene.materials.begin(), shot.scene.materials.end(),
                                      [](const auto& entry) { return entry.second.emission > 0.0f; });
    const float all = surfaces ? std::max(mean_light(shot, shot.scene, frame), lights) : lights;
    if (surfaces) shares.push_back({{}, all - lights});
    if (!(all > 0.0f)) return {};
    for (LightShare& s : shares) s.share /= all;
    std::stable_sort(shares.begin(), shares.end(), [](const LightShare& a, const LightShare& b) { return a.share > b.share; });
    return shares;
}

void Preview::render_final(const Shot& shot, int frame) {
    restart(shot, shot.scene, frame, {}, 1);
    target_rays_ = shot.trace.rays;
    look_ = shot.look;
    final_pixels_.clear();
    final_.emplace(Final{FrameTrace(renderer_, trace_, target_rays_), target_rays_});
    if (final_->trace.done()) { // nothing to trace: the frame is its background
        renderer_.read_pixels(final_pixels_, look_.to_post_process(), aspect_);
        final_.reset();
        copy_display_to(shown_);
    }
}

float Preview::final_progress() const {
    if (!final_ || final_->rays <= 0) return 1.0f;
    return 1.0f - (float)((double)final_->trace.remaining() / (double)final_->rays);
}

std::vector<uint8_t> Preview::take_final() {
    return final_ ? std::vector<uint8_t>{} : std::move(final_pixels_);
}

void Preview::hold() {
    if (!shown_.texture) return;
    // The display texture still holds what is shown: nothing has been drawn to it since the last refresh.
    copy_display_to(held_);
    held_bounds_ = image_bounds_;
}

void Preview::release_held() {
    if (held_.texture) glDeleteTextures(1, &held_.texture);
    held_ = {};
}
