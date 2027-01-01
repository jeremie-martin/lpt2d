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
// applied as the frame's is, a glow as large on the scene as it is there.
// Inside the frame a free view therefore shows what the frame shows, through
// its own pixels (but for the glow of light beyond the view's own edges).
//
// `render_final` renders the frame once more in exactly the submissions of
// RenderSession::render_shot; its pixels are those of the CLI, bit for bit.
//
// Needs a current GL 4.3 context; has no window of its own.

#include "objects.h"
#include "renderer.h"
#include "scene.h"
#include "session.h"
#include "sources.h"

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
    std::optional<Look> tried_look{}; // preview a style or preset without editing the shot
};

// A view of the shot other than its frame.
struct FreeView {
    Bounds bounds;             // the world rectangle shown; the raster has its shape
    int width = 0, height = 0; // the raster, in pixels

    bool operator==(const FreeView&) const = default;
};

// How much of the traced light in the frame comes from one source.
struct LightShare {
    Source source;
    float share = 0.0f;
};

class Preview {
public:
    explicit Preview(Sampling sampling = Sampling::Standard) : renderer_(sampling) {}
    ~Preview();

    // Bring the image up to date with `shot` and trace a step of it. A change
    // to anything but the look starts it again; in a free view the shot's
    // camera and canvas are part of the look, since they only say how large
    // the frame is. `scene` is what to render of the shot's scene (all of it,
    // unless objects are hidden). Without `view`, the image is the frame.
    void update(const Shot& shot, const Scene& scene, int frame, const PreviewOptions& options = {},
                const std::optional<FreeView>& view = {});
    // Whether the image is a free view, not the frame.
    bool free() const { return shown_.free; }

    // Whether the renderer is set up.
    bool ready() const { return ready_; }
    // The image so far, mip-mapped, with its top row at v = 1. Zero until a successful update.
    unsigned texture() const { return shown_.texture; }
    int width() const { return shown_.width; }
    int height() const { return shown_.height; }
    // The selected preview resolution, unaffected by temporary reductions while dragging.
    Canvas requested_size() const { return requested_; }
    // Whether the image has fewer pixels than the canvas or the view it shows.
    bool reduced() const { return shown_.reduced; }

    // The image as shown: RGB8, top row first.
    std::vector<uint8_t> pixels() const;

    int64_t rays() const { return renderer_.total_rays(); }
    int64_t rays_of_frame() const { return target_rays_; }
    // Nothing is left to trace: the frame has its rays, or the scene has no light.
    bool complete() const { return ready_ && !stale_ && !final_ && !changing_ && (rays() >= target_rays_ || renderer_.num_lights() == 0); }
    double trace_seconds() const { return trace_seconds_; } // spent tracing and accumulating this frame

    // Measures of the image as shown: tone and color, and with `whole` detail and edges too, which take longer.
    // Measured when asked for, at most a few times a second; empty before the first image. Between
    // two times they are of an earlier image, whose height they say.
    const Measures& measures(bool whole = true);
    // Expose the 99th percentile of the current light to 1.5 before styling.
    // Nothing if there is too little light to go by.
    std::optional<float> suggested_exposure();

    // The share of the traced light in the shot's frame that each source gives, largest first; the shares
    // add up to 1. Measured on the light itself, before the look, with a short render per source
    // on a small raster. Excludes body glow and fill. The image starts again afterwards.
    std::vector<LightShare> light_shares(const Shot& shot, int frame);

    // Render the whole of `shot` at full size as RenderSession does, one GPU
    // submission per update(); nothing else is traced meanwhile.
    void render_final(const Shot& shot, int frame);
    bool rendering_final() const { return final_.has_value(); }
    // Give the final frame up. What was traced of it stays: the preview goes on from there.
    void cancel_final() { final_.reset(); }
    // A failed submission may have changed only part of the renderer's state.
    void invalidate();
    float final_progress() const;
    // The finished frame: RGB8, top row first. Empty until it is done; handed over once.
    std::vector<uint8_t> take_final();

    // Transfer the finished texture to a reference picture, releasing the renderer separately.
    unsigned take_texture();
    // The world rectangle the image covers.
    Bounds image_bounds() const { return shown_.bounds; }

private:
    struct Image {
        unsigned texture = 0;
        int width = 0, height = 0;
        Bounds bounds{{-1, -1}, {1, 1}};
        bool free = false, reduced = false;
    };

    void restart(const Shot& shot, const Scene& scene, int frame, const std::optional<FreeView>& view, int divisor);
    void trace_step(bool first);
    void refresh();
    void show(); // what the display texture holds
    // How high the shot's frame is in pixels of the image, whether or not all of it is seen.
    float frame_height() const;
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
    Canvas requested_{0, 0};
    int full_width_ = 0, full_height_ = 0; // the raster before any reduction
    Bounds view_{{-1, -1}, {1, 1}}; // the world rectangle of the raster
    TraceConfig trace_{};
    int64_t target_rays_ = 0;
    Look look_{};
    float aspect_ = 1.0f;
    Bounds frame_{}; // the shot's frame, which a glow is measured by

    // Pacing.
    bool changing_ = false;   // the shot changed again soon after it had changed
    double changed_at_ = -1e9;
    double rays_per_ms_ = 2000.0;
    double refresh_ms_ = 0.0;
    double trace_seconds_ = 0.0;
    double refreshed_at_ = 0.0;
    Look shown_look_{};
    float shown_frame_height_ = 0.0f;
    int64_t shown_rays_ = -1;

    Image shown_; // stays, with where it is, until there is one of what is being rendered
    unsigned copy_fbo_[2] = {0, 0};

    Measures measures_{};
    Measurer measurer_;
    uint64_t shown_number_ = 0, measured_number_ = 0; // of the image shown, and of the one measured
    double measured_at_ = 0.0;
    bool measured_whole_ = false;

    struct Final {
        FrameTrace trace;
        int64_t rays;
    };
    std::optional<Final> final_;
    std::vector<uint8_t> final_pixels_;
};

// A second, independent preview. While it traces, the window can already show
// its progress. Once finished, only the mip-mapped texture needs to stay on the GPU.
class Reference {
public:
    explicit Reference(Sampling sampling) : sampling_(sampling) {}
    ~Reference() { clear(); }
    void select(Shot shot);
    void clear();
    // One step after presenting the window. Match the current preview's raster,
    // preserving the reference's framing, or share the same free camera.
    void step(Canvas size, int frame, std::optional<Bounds> free_bounds = {});
    bool complete() const { return texture_ != 0; }
    unsigned texture() const { return rendering_ ? rendering_->texture() : texture_; }
    float aspect() const { return raster_.aspect(); }
    float progress() const;

private:
    const Sampling sampling_;
    Shot shot_, scaled_;
    Canvas raster_{0, 0};
    int frame_ = 0;
    std::optional<FreeView> view_;
    std::optional<Preview> rendering_;
    unsigned texture_ = 0;
};
