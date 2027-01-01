#pragma once

#include <GL/glew.h>
#include <stddef.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "denoise.h"
#include "glow.h"
#include "gpu_scene.h"
#include "linespace.h"
#include "measure.h"
#include "neon.h"
#include "scene.h"  // for Bounds (cached by value in Renderer)

struct Look;
struct Scene;
struct TraceConfig;

class Renderer {
public:
    ~Renderer();

    // Set up in the current context, holding an image of one pixel. False when the GPU cannot
    // do it: OpenGL 4.3 is missing.
    bool init();
    // A cleared image of that size. Throws when the GPU cannot hold it in line space
    // (linespace.h); the renderer is then left with an image of one pixel.
    void resize(int width, int height);
    // Measure what a frame's time goes to (linespace.h). Changing it empties the image.
    void set_profiling(Profiling profiling);
    RenderProfile profile() const { return linespace_ ? linespace_->profile() : RenderProfile{}; }
    void shutdown();
    void clear();

    // Upload scene geometry, lights, and viewport transform to GPU
    // Undrawn paths need the shot's frame for the sky, independent of the allocated raster.
    void upload_scene(const Scene& scene, const Bounds& bounds, std::optional<Canvas> frame = {},
                      RayGrid grid = RayGrid::Standard);

    // Render fills, plus the light seen in glowing bodies and neon lamps.
    // The latter is multiplied by TraceConfig::intensity like the traced light.
    // With TraceConfig::denoise the bodies are numbered and uploaded as well, for denoising to draw where
    // each is when the light is shown (denoise.h).
    void upload_fills(const Scene& scene, const Bounds& bounds, const TraceConfig& cfg);

    // The same bodies and materials, with new lamps or sky.
    void relight(const Scene& scene, const Bounds& bounds);

    // Same scene, intensity, denoise and canvas, with no view-dependent sky.
    void reframe(const Bounds& bounds);

    // Record only what the uploaded view shows (plus a small border), so
    // that off-screen light costs nothing. Off, paths are recorded well beyond
    // the view, which is what read_segments is for.
    void set_clip_to_view(bool clip) { clip_to_view_ = clip; }

    // The most rays one dispatch traces: as many as leave room for all the pieces their paths can
    // have, within a budget and what the GPU takes. Of a depth no ray fits in it throws.
    int64_t most_rays(int depth) const;

    // How many segment records one piece of a ray's path can take in the uploaded scene: four where
    // a medium absorbs wavelengths differently (each is recorded on its own there), otherwise one.
    int records_per_piece() const { return records_per_piece_; }

    // Trace `rays` more rays, at most that many, into the segment buffer without drawing them.
    // cfg.batch_size says nothing here.
    void trace(const TraceConfig& cfg, int64_t rays);

    // Append the segments of the most recent trace, kSegmentFloats each (linespace.h). Colour is in
    // white-normalised XYZ and scaled so that each ray leaves its light
    // carrying the light's colour, which is (1, 1, 1) for the full spectrum.
    void read_segments(std::vector<float>& out);

    // Trace `rays` more rays and accumulate their segments.
    void trace_and_draw(const TraceConfig& cfg, int64_t rays);
    // Take in what has been traced. False if light was lost in it, where more met than could be added
    // up: the image is then empty again, with more room, and is to be traced from its first ray.
    bool settle();

    // Wait for the GPU to finish everything submitted so far. Throws if the
    // GPU reset the context meanwhile, in which case the frame is lost.
    void finish();

    // Apply a look to what has accumulated: into the RGB8 display texture. `frame_height` is the
    // height of the shot's frame in pixels of this image, which a glow is measured by; 0 when the
    // image is the frame.
    void update_display(const Look& look, float frame_height = 0.0f);
    // The same, and read it: RGB8, top row first.
    void read_pixels(std::vector<uint8_t>& out_rgb, const Look& look, float frame_height = 0.0f);
    // Measure the display texture as it stands, without reading it back.
    Measures measure(const MeasureRequest& request);
    // What the insides of the wanted shapes cover of an image that shows `bounds`: a byte a pixel,
    // top row first, 255 where the middle of the pixel is in one of them. Open shapes cover nothing.
    std::vector<uint8_t> region(const Scene& scene, const Bounds& bounds, int width, int height,
                                const std::function<bool(const Shape&)>& wanted);
    // The light itself, before the look is applied: linear sRGB floats, three
    // per pixel, top row first. A pixel holds the length of ray inside it
    // times the ray's colour, over its area in world units, per ray traced
    // and times the lights' intensity (what a look exposes), so it does not
    // depend on the ray count, the resolution or the zoom. Out-of-gamut colours keep their negative components.
    // At an `exposure` it is the light denoised for a look with that one, of fills uploaded to be denoised.
    void read_light(std::vector<float>& out_rgb, std::optional<float> exposure = {});

    // Make what denoising a frame of this size takes, so that a GPU that cannot hold it says so at once.
    void hold_denoiser();

    // What the denoiser knows besides the light, of fills uploaded to be denoised: a number for the bodies
    // each pixel is in, top row first, and what one ray going once across a pixel brings to read_light().
    void read_denoiser_input(std::vector<float>& bodies, float& a_ray);

    GLuint display_texture() const { return display_texture_; }
    int width() const { return width_; }
    int height() const { return height_; }
    int num_lights() const { return num_lights_; }
    int64_t total_rays() const { return total_rays_; }

    // What turns an accumulated value into light: each ray's part of the lights' power, per world unit,
    // so that light does not depend on the ray count, the image size or the zoom.
    float per_ray() const;

private:
    // The insides of some of a scene's closed shapes, each in one colour.
    struct Insides {
        GLuint vao = 0, vbo = 0;
        bool wide = false; // needs the range of 32-bit floats before exposure
        int once = 0;                              // the first vertices: fans that cover their shape once
        std::vector<std::pair<int, int>> outlines; // then a fan to each outline: its first vertex and how many
        bool empty() const { return once == 0 && outlines.empty(); }
        void upload(const Scene& scene, const std::function<std::optional<Vec3>(const Shape&)>& color_of);
        void drop();
    };
    void hold_bodies();
    void delete_places();
    void draw_bodies(const Bounds& bounds);
    // Into the framebuffer that is bound, cleared first; it has a stencil.
    void draw_insides(const Insides& insides, const Bounds& bounds, int width, int height);

    int width_ = 0, height_ = 0;
    bool clip_to_view_ = false;
    int records_per_piece_ = 1;
    double total_power_ = 0.0; // of the uploaded lights, at TraceConfig::intensity 1
    float intensity_ = 1.0f;
    bool uploaded_ = false;    // all of a scene
    double room_ = 1.0;        // LineSpace::discard
    size_t last_trace_capacity_ = 0;

    // Float accumulation FBO
    GLuint fbo_ = 0;
    GLuint float_texture_ = 0; // GL_RGB32F

    // --- Denoising ---
    Denoiser denoiser_;
    Insides places_;                                // a number to each body
    GLuint places_fbo_ = 0, places_texture_ = 0, places_stencil_ = 0;
    bool denoising_ = false;
    std::optional<float> denoised_at_;              // the exposure it was last denoised for, as far as floats reach
    GLuint denoised_ = 0;                           // owned by denoiser_
    void denoise(float exposure);

    // Display FBO (8-bit for ImGui / export)
    GLuint display_fbo_ = 0;
    GLuint display_texture_ = 0; // GL_RGB8

    // --- GPU tracing ---
    // Tracer layouts, each with and without contacts and surface overrides.
    enum class Tracer { General, SingleRun, SingleRunWithConics, Indexed, Count };
    std::optional<GLuint> trace_programs_[2][2][static_cast<size_t>(Tracer::Count)] = {};
    std::vector<SurfaceEmitter> emitters_;
    RayGrid indexed_grid_ = RayGrid::Standard;
    std::optional<GPUPrimitives> indexed_; // exact contents of the four resident primitive buffers when indexed
    GLuint trace_program_ = 0;

    // Scene SSBOs
    GLuint circle_ssbo_ = 0;
    GLuint segment_ssbo_ = 0;
    GLuint conic_ssbo_ = 0;
    GLuint light_ssbo_ = 0;
    GLuint light_shares_ssbo_ = 0;
    GLuint spectral_lines_ssbo_ = 0;
    GLuint ellipse_ssbo_ = 0;
    GLuint run_ssbo_ = 0; // ray index or bounding circles for runs of outline pieces
    GLuint material_ssbo_ = 0;
    GLuint region_ssbo_ = 0;
    int num_circles_ = 0;
    int num_segment_runs_ = 0, num_runs_ = 0;
    int num_regions_ = 0;
    int num_ellipses_ = 0;
    int num_lights_ = 0;

    // Wavelength LUT texture
    GLuint wavelength_lut_ = 0;

    // The segments the tracer wrote, and how many
    GLuint output_ssbo_ = 0;
    GLuint traced_count_buffer_ = 0;
    size_t max_output_segments_ = 0;

    int64_t total_rays_ = 0;
    int64_t last_trace_rays_ = 0;


    // --- Fill pass (shape interiors) ---
    GLuint fill_program_ = 0;
    Insides fills_, bodies_;      // the fills, in colours of the display, and the light of bodies that glow, in any
    GLenum inside_format_ = 0;
    struct InsideTarget {         // each resolved into a texture of its own, sampled in postprocess.frag
        GLuint fbo = 0, texture = 0;
    } fill_target_, bodies_target_;
    GLuint fill_ms_fbo_ = 0;      // Multisample render target (4x MSAA)
    GLuint fill_ms_rbo_ = 0;      // multisample renderbuffer
    GLuint fill_ms_stencil_ = 0;  // and its stencil: whether an outline goes round each sample
    GLint fill_loc_bounds_min_ = -1;
    GLint fill_loc_view_scale_ = -1;
    GLint fill_loc_view_offset_ = -1;
    GLint fill_loc_resolution_ = -1;

    // --- The display stage ---
    GLuint pp_program_ = 0;
    GLuint pp_vao_ = 0;
    GLuint aces_hues_ = 0;

    Glow glow_;
    NeonGlow neon_;

    float viewport_scale_ = 1.0f;
    float viewport_offset_x_ = 0.0f;
    float viewport_offset_y_ = 0.0f;

    Bounds last_upload_bounds_{}; // what the image shows of the world
    std::unique_ptr<Measurer> measurer_; // made by the first request

    // Uniforms of the display stage
    struct {
        GLint light, to_light, fill, any_fills, bodies, any_glows, exposure, depth, color, white, white_softness, spread, glow, background, opacity, excess;
        GLint zones, grade, curve, shadow_tone, highlight_tone, style, style_gain;
    } pp_loc_{};

    void upload_lights(const Scene& scene, const Bounds& bounds, Canvas frame);
    void set_view(const Bounds& bounds);
    void draw_fills(const Bounds& bounds);
    void clear(double room);
    bool create_framebuffers();
    void delete_framebuffers();
    bool create_inside_buffers(GLenum format);
    void delete_inside_buffers();
    GLuint trace_program(bool surfaces, bool single_word, Tracer variant);
    bool create_fill_shader();
    bool create_pp_shader();
    // Traced segments are accumulated in line space (linespace.h): deposited as they are
    // traced, and resolved into the accumulation buffer before anything reads it.
    bool hold(int width, int height);
    void flush_linespace();
    std::unique_ptr<LineSpace> linespace_;
    Profiling profiling_ = Profiling::Off;
    void create_wavelength_lut();
};
