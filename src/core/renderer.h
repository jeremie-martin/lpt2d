#pragma once

#include "gpu_image_analysis.h"
#include "image_analysis.h"

#include <GL/glew.h>
#include <stddef.h>
#include <cstdint>
#include <memory>
#include <vector>

#include "linespace.h"
#include "scene.h"  // for Bounds (cached by value in Renderer)

struct PostProcess;
struct Scene;
struct TraceConfig;

struct VignetteFrame {
    float center[2] = {0.5f, 0.5f};
    float inv_size[2] = {1.0f, 1.0f};
    float x_scale = 1.0f;
};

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
    void upload_scene(const Scene& scene, const Bounds& bounds);

    // Update only the viewport transform (for pan/zoom without re-uploading geometry)
    void update_viewport(const Bounds& bounds);

    // Triangulate and render filled shape interiors into the fill texture
    void upload_fills(const Scene& scene, const Bounds& bounds);

    // Re-render cached fill geometry with updated viewport (for pan/zoom)
    void redraw_fills(const Bounds& bounds);

    // Record only what the uploaded view shows (plus a small border), so
    // that off-screen light costs nothing. Off, paths are recorded well beyond
    // the view, which is what read_segments is for.
    void set_clip_to_view(bool clip) { clip_to_view_ = clip; }

    // Trace cfg.batch_size * num_dispatches rays into the segment buffer
    // without drawing them.
    void trace(const TraceConfig& cfg, int num_dispatches = 1);

    // The segments of the most recent trace, ten floats each: start x, y,
    // end x, y, colour at the start (3) and at the end (3). Colour is in
    // white-normalised XYZ and scaled so that each ray leaves its light
    // carrying the light's colour, which is (1, 1, 1) for the full spectrum.
    void read_segments(std::vector<float>& out);

    // Trace one batch of rays and accumulate its segments.
    void trace_and_draw(const TraceConfig& cfg);

    // Trace N batches, then accumulate their segments together.
    void trace_and_draw_multi(const TraceConfig& cfg, int num_dispatches);

    // How many segment records one piece of a ray's path can take in the
    // uploaded scene: four where a medium absorbs wavelengths differently
    // (each is recorded on its own there), otherwise one.
    int records_per_piece() const { return records_per_piece_; }

    // Wait for the GPU to finish everything submitted so far. Throws if the
    // GPU reset the context meanwhile, in which case the frame is lost.
    void finish();

    // Post-process the current accumulation buffer into the final RGB8 display texture.
    void update_display(const PostProcess& pp, float display_aspect = 0.0f,
                        const VignetteFrame* vignette_frame = nullptr);
    // Read final RGB pixels for image output. When analysis outputs are requested,
    // metrics are produced from the GPU display texture before the pixel readback.
    void read_pixels(std::vector<uint8_t>& out_rgb, const PostProcess& pp, float display_aspect = 0.0f,
                     const VignetteFrame* vignette_frame = nullptr, ImageStats* out_metrics = nullptr,
                     FrameAnalysis* out_analysis = nullptr);
    // The light itself, before the look is applied: linear sRGB floats, three
    // per pixel, top row first. A pixel holds the length of ray inside it
    // times the ray's colour, over its area in world units, per ray traced
    // and times the lights' intensity (what NormalizeMode::Rays displays at
    // exposure 0), so it does not depend on the ray count, the resolution or
    // the zoom. Out-of-gamut colours keep their negative components.
    void read_light(std::vector<float>& out_rgb);

    GLuint display_texture() const { return display_texture_; }
    int width() const { return width_; }
    int height() const { return height_; }
    int num_lights() const { return num_lights_; }
    int64_t total_rays() const { return total_rays_; }

    // Compute current max luminance from the float accumulation buffer (CPU readback).
    // What turns an accumulated value into light: light is per ray traced and per world unit,
    // so it does not depend on the ray count, the image size or the zoom.
    float per_ray() const;
    // The most light in any pixel: the reference at which NormalizeMode::Fixed shows what Max does.
    float max_light();
    // The light the last update_display showed as 1 before exposure, whatever the normalisation
    // was: the reference at which NormalizeMode::Fixed shows the same image, from any camera.
    float display_reference() const { return display_reference_; }

    // Analyze the current display FBO. Callers that need authored-camera
    // semantics must render/upload this Renderer with authored-camera bounds
    // first; the GUI Stats path uses a dedicated renderer for that reason.
    FrameAnalysis run_frame_analysis(const FrameAnalysisParams& params = {});

private:
    int width_ = 0, height_ = 0;
    bool clip_to_view_ = false;
    int records_per_piece_ = 1;
    float total_light_intensity_ = 0.0f;
    size_t last_trace_capacity_ = 0;

    // Float accumulation FBO
    GLuint fbo_ = 0;
    GLuint float_texture_ = 0; // GL_RGB32F

    // Display FBO (8-bit for ImGui / export)
    GLuint display_fbo_ = 0;
    GLuint display_texture_ = 0; // GL_RGB8

    // --- GPU tracing ---
    GLuint trace_program_ = 0;

    // Scene SSBOs
    GLuint circle_ssbo_ = 0;
    GLuint segment_ssbo_ = 0;
    GLuint conic_ssbo_ = 0;
    GLuint light_ssbo_ = 0;
    GLuint light_weights_ssbo_ = 0;
    GLuint spectral_lines_ssbo_ = 0;
    GLuint ellipse_ssbo_ = 0;
    GLuint run_ssbo_ = 0; // circles around runs of outline pieces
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

    uint32_t batch_counter_ = 0;
    int64_t total_rays_ = 0;
    int64_t last_trace_rays_ = 0;


    // --- Fill pass (shape interiors) ---
    GLuint fill_program_ = 0;
    GLuint fill_vao_ = 0;
    GLuint fill_vbo_ = 0;
    int fill_vertex_count_ = 0;
    int fill_convex_count_ = 0;                     // the first vertices: fans that cover their shape once
    std::vector<std::pair<int, int>> fill_outlines_; // then a fan to each outline: its first vertex and how many
    GLuint fill_fbo_ = 0;         // Resolve target (regular texture for post-process sampling)
    GLuint fill_texture_ = 0;     // GL_RGB16F, sampled in postprocess.frag
    GLuint fill_ms_fbo_ = 0;      // Multisample render target (4x MSAA)
    GLuint fill_ms_rbo_ = 0;      // GL_RGB16F multisample renderbuffer
    GLuint fill_ms_stencil_ = 0;  // and its stencil: the turns an outline makes about each sample
    GLint fill_loc_bounds_min_ = -1;
    GLint fill_loc_view_scale_ = -1;
    GLint fill_loc_view_offset_ = -1;
    GLint fill_loc_resolution_ = -1;

    // --- Post-processing ---
    GLuint pp_program_ = 0;
    GLuint pp_vao_ = 0;

    // Compute shader max reduction

    float accumulated_max_ = -1.0f; // largest accumulated value; negative when not known
    float display_reference_ = 0.0f;
    float viewport_scale_ = 1.0f;
    float viewport_offset_x_ = 0.0f;
    float viewport_offset_y_ = 0.0f;
    std::vector<uint8_t> rgb_row_buffer_;

    // Cached from upload_scene() / update_viewport() so run_frame_analysis
    // can run with no scene context from the caller.
    Bounds last_upload_bounds_{};
    std::vector<LightRef> light_refs_;

    // GPU frame analyser. Lifetime tied to this Renderer; init() in
    // Renderer::init() after the GL context is current, shutdown() in
    // Renderer::shutdown().
    GpuImageAnalyzer analyzer_;

    // Cached PP uniform locations
    GLint loc_max_val_ = -1;
    GLint loc_exposure_ = -1;
    GLint loc_contrast_ = -1;
    GLint loc_inv_gamma_ = -1;
    GLint loc_tonemap_ = -1;
    GLint loc_white_point_ = -1;
    GLint loc_float_tex_ = -1;
    GLint loc_fill_tex_ = -1;
    GLint loc_ambient_ = -1;
    GLint loc_background_ = -1;
    GLint loc_opacity_ = -1;
    GLint loc_saturation_ = -1;
    GLint loc_vignette_ = -1;
    GLint loc_vignette_radius_ = -1;
    GLint loc_vignette_center_ = -1;
    GLint loc_vignette_inv_size_ = -1;
    GLint loc_vignette_x_scale_ = -1;
    GLint loc_temperature_ = -1;
    GLint loc_highlights_ = -1;
    GLint loc_shadows_ = -1;
    GLint loc_hue_rot_ = -1;
    GLint loc_grain_ = -1;
    GLint loc_grain_seed_ = -1;
    GLint loc_chromatic_aberration_ = -1;

    bool create_framebuffers();
    void delete_framebuffers();
    bool create_trace_shader();
    bool create_fill_shader();
    bool create_pp_shader();
    void draw_trace_output(GLuint output_ssbo, GLuint traced_count, size_t capacity, int64_t rays, float intensity);
    // Traced segments are accumulated in line space (linespace.h): deposited as they are
    // traced, and resolved into the accumulation buffer before anything reads it.
    bool hold(int width, int height);
    void flush_linespace();
    std::unique_ptr<LineSpace> linespace_;
    Profiling profiling_ = Profiling::Off;
    float last_trace_intensity_ = 1.0f;
    void create_wavelength_lut();
    float compute_max_gpu(float percentile = 1.0f);
};
