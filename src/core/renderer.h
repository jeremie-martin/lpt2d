#pragma once

#include <GL/glew.h>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "denoise.h"
#include "ears.h"
#include "gl_shader_utils.h"
#include "glow.h"
#include "gpu_scene.h"
#include "linespace.h"
#include "measure.h"
#include "neon.h"
#include "scene.h"  // for Bounds (cached by value in Renderer)

struct Look;
struct Scene;
struct TraceConfig;

// One path sampler per renderer. Deposition only needs the segment format.
enum class Sampling { Standard, Weighted };
inline constexpr Sampling kDefaultSampling = Sampling::Weighted; // everywhere: GUI, CLI and Python
Sampling parse_sampling(std::string_view name);

class Renderer {
public:
    explicit Renderer(Sampling sampling = kDefaultSampling) : sampling_(sampling) {}
    ~Renderer();

    // Set up in the current context, holding an image of one pixel. False when the GPU cannot
    // do it: OpenGL 4.3 is missing.
    bool init();
    // A cleared image of that size. Throws when the GPU cannot hold it in line space
    // (linespace.h); the renderer is then left with an image of one pixel.
    void resize(int width, int height);
    // Measure what a frame's time goes to (linespace.h). Changing it empties the image.
    void set_profiling(Profiling profiling);
    RenderProfile profile() const {
        if (!linespace_) return {};
        auto result = linespace_->profile();
        result.trace_ms = trace_ms_;
        return result;
    }
    void shutdown();
    void clear();

    // Upload scene geometry, lights, and viewport transform to GPU
    // Undrawn paths need the shot's frame for the sky, independent of the allocated raster.
    enum class Output { Image, Paths, Pilot };
    void upload_scene(const Scene& scene, const Bounds& bounds, std::optional<Canvas> frame = {},
                      RayGrid grid = RayGrid::Standard, Output output = Output::Image);
    // EARS (ears_gl.cpp). These invalidate the upload. A fitted policy survives scene changes.
    ears::Pilot trace_pilot(const Shot& shot, const Bounds& bounds, const TraceConfig& cfg, int rays, uint32_t seed);
    void set_ears(const ears::Policy& policy);
    void clear_ears();

    // Render fills, plus the light seen in glowing bodies and neon lamps.
    // The latter is multiplied by TraceConfig::intensity like the traced light.
    // With TraceConfig::denoise the bodies are numbered and uploaded as well, for denoising to draw where
    // each is when the light is shown (denoise.h).
    void upload_fills(const Scene& scene, const Bounds& bounds, const TraceConfig& cfg);

    // After upload_scene and upload_fills, with the same placed bodies and
    // materials. Lamps, sky, view and intensity can change.
    // Returns true if the lights still generate the very same paths.
    bool relight(const Scene& scene, const Bounds& bounds, const TraceConfig& cfg);

    // Same scene, intensity, denoise and canvas, with no view-dependent sky.
    void reframe(const Bounds& bounds);
    const Bounds& view() const { return last_upload_bounds_; }

    // Maximum primaries in the next submission. Storage follows the
    // observed record density. Traversal has an independent hard limit.
    int64_t most_rays(int depth) const;

    // At most four records if wavelengths are drawn separately, one with packets.
    int records_per_piece() const { return records_per_piece_; }

    // With Output::Paths, collect every batch without drawing. Each record
    // holds kSegmentFloats (linespace.h). Colour is in white-normalised XYZ.
    struct Paths {
        static constexpr size_t kDefaultBytes = 512u << 20;
        size_t max_bytes = kDefaultBytes;
        uint32_t primaries = 0;
        std::vector<float> rows;
    };
    void append_paths(const TraceConfig& cfg, int64_t rays, Paths& out);

    // Trace `rays` more rays and accumulate their segments.
    void trace_and_draw(const TraceConfig& cfg, int64_t rays);
    // Take in what has been traced. False if light was lost in it, where more met than could be added
    // up: the image is then empty again, with more room, and is to be traced from its first ray.
    bool settle(LineSpace::Resolve mode = LineSpace::Resolve::Commit);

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
    friend class LightLayers;
    // The insides of some of a scene's closed shapes, each in one colour.
    struct Insides {
        GLuint vao = 0, vbo = 0;
        bool wide = false; // needs the range of 32-bit floats before exposure
        struct Fan {
            int first, count;
            Vec3 color;
        };
        std::vector<Fan> rounds;
        std::vector<std::vector<Fan>> outlines; // one fan per contour of each outline
        bool empty() const { return rounds.empty() && outlines.empty(); }
        void upload(const Scene& scene, const std::function<std::optional<Vec3>(const Shape&)>& color_of);
        void drop();
    };
    void hold_bodies();
    void delete_places();
    void draw_bodies(const Bounds& bounds);
    // Into the framebuffer that is bound, cleared first; it has a stencil.
    void draw_insides(const Insides& insides, const Bounds& bounds, int width, int height);

    int width_ = 0, height_ = 0;
    SegmentFormat segment_format_ = SegmentFormat::Exponential;
    std::optional<Canvas> trace_canvas_; // undrawn paths keep the shot's view
    int records_per_piece_ = 1;
    double total_power_ = 0.0; // of the uploaded lights, at TraceConfig::intensity 1
    float intensity_ = 1.0f;
    bool uploaded_ = false;    // all of a scene
    double room_ = 1.0;        // LineSpace::discard

    // Floating point render targets. A sampled layer can exchange places
    // with the working image without copying any pixels.
    struct Target {
        GLuint fbo = 0, texture = 0;
        bool create(int width, int height, GLenum format = GL_RGB32F);
        void drop();
    };
    Target light_, preview_;
    bool preview_current_ = false;

    // --- Denoising ---
    Denoiser denoiser_;
    Insides places_;                                // a number to each body
    GLuint places_fbo_ = 0, places_texture_ = 0, places_stencil_ = 0;
    bool denoising_ = false;
    std::optional<float> denoised_at_;              // the exposure it was last denoised for, as far as floats reach
    GLuint denoised_ = 0;                           // owned by denoiser_
    void upload_places(const Scene& scene, bool wanted);
    void denoise(float exposure);

    // Display FBO (8-bit for ImGui / export)
    GLuint display_fbo_ = 0;
    GLuint display_texture_ = 0; // GL_RGB8
    GLuint readback_ = 0; // top row first, allocated on the first RGB read

    // --- GPU tracing ---
    ComputeLimits limits_;
    // Tracer layouts by segment format, geometry, materials and sampling.
    enum class Tracer { General, SingleRun, SingleRunWithConics, Indexed };
    enum class EarsPass : uint8_t { Off, Pilot, Full, Roulette, Split };
    EarsPass ears_pass_ = EarsPass::Off; // program selected at upload
    // Installed policy. A pilot is a separate upload and cannot replace
    // these fields until fitting and uploading the new table both succeed.
    struct {
        GLuint table = 0;
        EarsPass pass = EarsPass::Off;
        bool reserve_all_children = false; // a replay exceeded the traversal budget
    } policy_;
    int64_t records_per_ray_ = 0;
    int64_t frame_records_ = 0;
    bool reserve_full_paths_ = false; // this frame exceeded the storage budget
    struct TraceKey {
        SegmentFormat format;
        Tracer variant;
        EarsPass ears;
        bool surfaces, single_word, dispersive;
        auto operator<=>(const TraceKey&) const = default;
    };
    std::map<TraceKey, GLuint> trace_programs_;
    std::vector<SurfaceEmitter> emitters_;
    RayGrid indexed_grid_ = RayGrid::Standard;
    std::optional<GPUPrimitives> indexed_; // exact contents of the four resident primitive buffers when indexed
    std::optional<GPULighting> lighting_; // the full scene, even while tracing individual sources
    GLuint trace_program_ = 0;

    // Scene SSBOs
    GLuint circle_ssbo_ = 0;
    GLuint segment_ssbo_ = 0;
    GLuint conic_ssbo_ = 0;
    GLuint light_ssbo_ = 0;
    uint32_t light_stream_ = 0;
    double width_per_radian_ = 0.0;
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
    GLuint wavelength_quantiles_ = 0;

    // The segments the tracer wrote, and how many
    struct TraceBuffer {
        TraceBuffer() = default;
        TraceBuffer(const TraceBuffer&) = delete;
        TraceBuffer& operator=(const TraceBuffer&) = delete;
        ~TraceBuffer() { release(); }

        GLuint id = 0;
        size_t bytes = 0;
        void reserve(size_t size, GLenum usage = GL_DYNAMIC_COPY);
        void release();
    };
    TraceBuffer output_, branches_;
    GLuint traced_count_buffer_ = 0;

    static constexpr int64_t kTraceBytes = 640'000'000; // one segment buffer or the full uncompressed pilot
    struct TraceLimit {
        int64_t rays, capacity;
        int64_t worst, estimate; // records per primary for the safety bound and first allocation
    };
    TraceLimit trace_limit(int depth, EarsPass pass) const;

    int64_t total_rays_ = 0;


    // --- Fill pass (shape interiors) ---
    GLuint fill_program_ = 0;
    Insides fills_, bodies_;      // the fills, in colours of the display, and the light of bodies that glow, in any
    float body_intensity_ = 1.0f; // baked into the glowing bodies' vertex colours
    GLenum inside_format_ = 0;
    Target fill_target_, bodies_target_;
    GLuint fill_ms_fbo_ = 0;      // Multisample render target (4x MSAA)
    GLuint fill_ms_rbo_ = 0;      // multisample renderbuffer
    GLuint fill_ms_stencil_ = 0;  // and its stencil: whether an outline goes round each sample
    GLint fill_loc_bounds_min_ = -1;
    GLint fill_loc_view_scale_ = -1;
    GLint fill_loc_view_offset_ = -1;
    GLint fill_loc_resolution_ = -1;
    GLint fill_loc_color_ = -1;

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

    bool upload_lights(const Scene& scene, const Bounds& bounds, Canvas frame);
    void set_lights(const GPULighting& gpu, uint32_t stream);
    void set_view(const Bounds& bounds);
    void upload_bodies(const Scene& scene, float intensity);
    void draw_fills(const Bounds& bounds);
    void clear(double room);
    struct PilotBatch { GLuint buffer, base, seed; };
    int64_t trace(const TraceConfig& cfg, int64_t rays, const TraceLimit& limit,
                  const PilotBatch* observations = nullptr);
    void read_segments(Paths& out, int64_t capacity);
    bool create_framebuffers();
    void delete_framebuffers();
    bool create_inside_buffers(GLenum format);
    void delete_inside_buffers();
    GLuint trace_program(TraceKey key);
    bool create_fill_shader();
    bool create_pp_shader();
    // Traced segments are accumulated in line space (linespace.h): deposited as they are
    // traced, and resolved into the accumulation buffer before anything reads it.
    bool hold(int width, int height);
    const Target& resolve_light(LineSpace::Resolve mode);
    std::unique_ptr<LineSpace> linespace_;
    const Sampling sampling_;
    Profiling profiling_ = Profiling::Off;
    double trace_ms_ = 0.0;
    void create_wavelength_lut();
};
