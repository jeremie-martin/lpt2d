#pragma once

// The shot, rendered a little at a time: its frame, or a free view of it.
//
// The frame is the one the headless path renders: the shot's camera on its
// canvas, the same tracer, line-space accumulation and look, up to the shot's
// ray count and no further. The rays are the same ones (a ray's random numbers
// depend on its number in the frame, not on how the frame is split); only the
// split into steps differs, sized here to keep the window responsive, which
// changes nothing but the random rounding of lines to pixels.
//
// A free view is the same rays seen by another camera on another raster: the
// world rectangle the window looks at, at the window's size. Light is per ray
// and per world unit, so it is the same light at any zoom, and the look is
// applied as the frame's is: what is brightness 1 is what it is in the frame,
// and what the look places in the frame (the vignette, the chromatic
// aberration) stays on the frame. Inside the frame a free view therefore
// shows what the frame shows, through its own pixels.
//
// `render_final` renders the frame once more in exactly the submissions of
// RenderSession::render_frame; its pixels are those of the CLI, bit for bit.
//
// Needs a current GL 4.3 context; has no window of its own.

#include "image_analysis.h"
#include "objects.h"
#include "renderer.h"
#include "scene.h"
#include "session.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct PreviewOptions {
    int divisor = 1;      // render at 1/divisor of the canvas size
    bool paused = false;  // trace nothing
    // While the shot keeps changing (something is being dragged), every update
    // starts the frame again, and what limits the rate is gathering line space
    // into an image, which costs in proportion to its pixels. So render about
    // half a million pixels until the changes stop, then the frame at its size.
    bool coarse_while_changing = true;
};

// A view of the shot other than its frame.
struct FreeView {
    Bounds bounds;             // the world rectangle shown; the raster has its shape
    int width = 0, height = 0; // the raster, in pixels

    bool operator==(const FreeView&) const = default;
};

// How much of the light in the frame comes from one light.
struct LightShare {
    ObjectRef light; // without an id: the surfaces that shine, together
    float share = 0.0f;
};

class Preview {
public:
    ~Preview();

    // Bring the image up to date with `shot` and trace a step of it. A change
    // to anything but the look starts it again; in a free view the shot's
    // camera and canvas are part of the look, since they only say where the
    // frame is. `scene` is what to render of the shot's scene (all of it,
    // unless objects are hidden). Without `view`, the image is the frame.
    void update(const Shot& shot, const Scene& scene, int frame, const PreviewOptions& options = {},
                const std::optional<FreeView>& view = {});
    // Whether the image is a free view, not the frame.
    bool free() const { return free_; }

    // Whether the renderer is set up. If the first update throws, it is not, and no later one will work.
    bool ready() const { return ready_; }
    // The image so far, mip-mapped, with its top row at v = 1. Zero until the first update.
    unsigned texture() const { return shown_.texture; }
    int width() const { return width_; }
    int height() const { return height_; }
    // Whether the image has fewer pixels than the canvas or the view it shows.
    bool reduced() const { return width_ < full_width_; }

    // The image as shown: RGB8, top row first.
    std::vector<uint8_t> pixels();

    int64_t rays() const { return renderer_.total_rays(); }
    int64_t rays_of_frame() const { return target_rays_; }
    // Nothing is left to trace: the frame has its rays, or the scene has no light.
    bool complete() const { return ready_ && !final_ && !changing_ && (rays() >= target_rays_ || renderer_.num_lights() == 0); }
    double trace_seconds() const { return trace_seconds_; } // spent tracing and accumulating this frame
    double step_ms() const { return step_ms_; }
    double refresh_ms() const { return refresh_ms_; }

    // Statistics of the image as shown. Measured when asked for, at most a few times a second.
    const FrameAnalysis& analysis();
    // The `normalize_ref` that makes NormalizeMode::Fixed show this frame, finished, as NormalizeMode::Max
    // would. It is the frame's brightest pixel that is measured: zero in a free view.
    float fixed_reference();

    // The share of the light in the shot's frame that each light gives, largest first; the shares
    // add up to 1. Measured on the light itself, before the look, with a short render per light
    // on a small raster: the image is started again afterwards. Empty if nothing shines.
    std::vector<LightShare> light_shares(const Shot& shot, int frame);

    // Render the whole of `shot` at full size as RenderSession does, one GPU
    // submission per update(); nothing else is traced meanwhile.
    void render_final(const Shot& shot, int frame);
    bool rendering_final() const { return final_.has_value(); }
    // Give the final frame up. What was traced of it stays: the preview goes on from there.
    void cancel_final() { final_.reset(); }
    float final_progress() const;
    // The finished frame: RGB8, top row first. Empty until it is done; handed over once.
    std::vector<uint8_t> take_final();

    // Keep a copy of the image as shown now, to compare later ones with.
    void hold();
    void release_held();
    unsigned held_texture() const { return held_.texture; }
    Bounds held_bounds() const { return held_bounds_; }
    // The world rectangle the image covers.
    Bounds image_bounds() const { return image_bounds_; }

private:
    struct Image {
        unsigned texture = 0;
        int width = 0, height = 0;
    };

    void restart(const Shot& shot, const Scene& scene, int frame, const std::optional<FreeView>& view, int divisor);
    void trace_step(bool first);
    void refresh();
    void copy_display_to(Image& image);
    PostProcess look_now() const;
    // Where the shot's frame lies in the image, for a free view; null for the frame itself.
    const VignetteFrame* frame_in_image();
    float mean_light(const Shot& shot, const Scene& scene, int frame);

    Renderer renderer_;
    bool ready_ = false;
    int width_ = 0, height_ = 0;
    struct Refused {
        int width, height;
        std::string why;
    };
    std::optional<Refused> refused_; // the size the GPU last refused

    // What is being rendered.
    Scene scene_;
    bool free_ = false;
    bool stale_ = false; // the renderer was used for something else: start again whatever is asked
    Bounds camera_{};  // as uploaded: the shot's camera, or the free view
    int full_width_ = 0, full_height_ = 0; // the raster before any reduction
    Bounds image_bounds_{{-1, -1}, {1, 1}};
    TraceConfig trace_{};
    int64_t target_rays_ = 0;
    Look look_{};
    float aspect_ = 1.0f;
    Bounds frame_{};                // the shot's frame, which a free view places the look on
    VignetteFrame frame_in_image_{};
    // What the frame showed as 1 when it was last rendered normalised by its brightest pixel;
    // zero if it was not. A free view cannot measure it: it does not see the frame's pixels.
    float frame_reference_ = 0.0f;

    // Pacing.
    bool changing_ = false;   // the shot changed again soon after it had changed
    double changed_at_ = -1e9;
    double rays_per_ms_ = 2000.0;
    double step_ms_ = 0.0, refresh_ms_ = 0.0;
    double trace_seconds_ = 0.0;
    double refreshed_at_ = 0.0;
    PostProcess shown_look_{};
    Bounds shown_frame_{};
    int64_t shown_rays_ = -1;

    Image shown_, held_;
    Bounds held_bounds_{};
    unsigned copy_fbo_[2] = {0, 0};

    FrameAnalysis analysis_{};
    int64_t analysed_rays_ = -1;
    PostProcess analysed_look_{};
    double analysed_at_ = 0.0;

    struct Final {
        FrameTrace trace;
        int64_t rays;
    };
    std::optional<Final> final_;
    std::vector<uint8_t> final_pixels_;
};
