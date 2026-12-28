#pragma once

#include <GL/glew.h>
#include <stddef.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "glow.h"
#include "linespace.h"
#include "measure.h"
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
    void upload_scene(const Scene& scene, const Bounds& bounds, std::optional<Canvas> frame = {});

    // Update only the viewport transform (for pan/zoom without re-uploading geometry)
    void update_viewport(const Bounds& bounds);

    // Render what the insides of shapes show: the fill of each, and apart from it the light of the
    // ones that glow, which is multiplied by `intensity` (TraceConfig) as the traced light is
    void upload_fills(const Scene& scene, const Bounds& bounds, float intensity);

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
    void read_light(std::vector<float>& out_rgb);

    GLuint display_texture() const { return display_texture_; }
    int width() const { return width_; }
    int height() const { return height_; }
    int num_lights() const { return num_lights_; }
    int64_t total_rays() const { return total_rays_; }

    // What turns an accumulated value into light: light is per ray traced and per world unit,
    // so it does not depend on the ray count, the image size or the zoom.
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
    // Into the framebuffer that is bound, cleared first; it has a stencil.
    void draw_insides(const Insides& insides, const Bounds& bounds, int width, int height);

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
    // The tracer without and with surfaces that are not their body's own and bodies that touch
    // (trace.comp, "Surfaces"); the second is compiled for the first scene that has one.
    GLuint trace_programs_[2] = {};
    bool surfaces_ = false; // whether the scene has one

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
    Insides fills_, bodies_;      // the fills, in colours of the display, and the light of bodies that glow, in any
    GLenum inside_format_ = 0;
    struct InsideTarget {         // each resolved into a texture of its own, sampled in postprocess.frag
        GLuint fbo = 0, texture = 0;
    } fill_target_, bodies_target_;
    GLuint fill_ms_fbo_ = 0;      // Multisample render target (4x MSAA)
    GLuint fill_ms_rbo_ = 0;      // multisample renderbuffer
    GLuint fill_ms_stencil_ = 0;  // and its stencil: the turns an outline makes about each sample
    GLint fill_loc_bounds_min_ = -1;
    GLint fill_loc_view_scale_ = -1;
    GLint fill_loc_view_offset_ = -1;
    GLint fill_loc_resolution_ = -1;

    // --- The display stage ---
    GLuint pp_program_ = 0;
    GLuint pp_vao_ = 0;
    GLuint aces_hues_ = 0;

    Glow glow_;

    float viewport_scale_ = 1.0f;
    float viewport_offset_x_ = 0.0f;
    float viewport_offset_y_ = 0.0f;
    std::vector<uint8_t> rgb_row_buffer_;

    Bounds last_upload_bounds_{}; // what the image shows of the world
    std::unique_ptr<Measurer> measurer_; // made by the first request

    // Uniforms of the display stage
    struct {
        GLint light, to_light, fill, bodies, any_glows, exposure, depth, color, white, white_softness, spread, glow, background, opacity, excess;
        GLint zones, grade, curve, shadow_tone, highlight_tone, style, style_gain;
    } pp_loc_{};

    bool create_framebuffers();
    void delete_framebuffers();
    bool create_inside_buffers(GLenum format);
    void delete_inside_buffers();
    bool create_trace_shader(bool surfaces);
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
};
