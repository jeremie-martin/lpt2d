#include "renderer.h"

#include "finish.h"

#include "color.h"
#include "geometry.h"
#include "outline.h"
#include "gl_shader_utils.h"
#include "scene.h"
#include "shaders.h"
#include "spectrum.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <iterator>
#include <map>
#include <numeric>
#include <string>
#include <string_view>
#include <stdexcept>
#include <utility>
#include <variant>

// One seed per frame: the same for every frame in Deterministic mode, so
// that noise does not flicker; different per frame in Decorrelated mode.
static uint32_t trace_seed(const TraceConfig& cfg) {
    if (cfg.seed_mode == SeedMode::Deterministic)
        return 42u;
    uint32_t value = static_cast<uint32_t>(cfg.frame) + 0x9e3779b9u;
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

// Direction numbers of Sobol dimensions 2 to 5 (Joe & Kuo), 32 each; the
// first dimension is bit reversal and needs none.
static std::array<uint32_t, 128> sobol_directions() {
    struct Dim {
        int degree;
        uint32_t coeffs;
        uint32_t m[3];
    };
    constexpr Dim dims[4] = {{1, 0, {1, 0, 0}}, {2, 1, {1, 3, 0}}, {3, 1, {1, 3, 1}}, {3, 2, {1, 1, 1}}};
    std::array<uint32_t, 128> out{};
    for (int d = 0; d < 4; ++d) {
        const int s = dims[d].degree;
        uint32_t m[32];
        for (int k = 0; k < s; ++k)
            m[k] = dims[d].m[k];
        for (int k = s; k < 32; ++k) {
            m[k] = m[k - s] ^ (m[k - s] << s);
            for (int i = 1; i < s; ++i)
                if ((dims[d].coeffs >> (s - 1 - i)) & 1u)
                    m[k] ^= m[k - i] << i;
        }
        for (int k = 0; k < 32; ++k)
            out[32 * d + k] = m[k] << (31 - k);
    }
    return out;
}

constexpr size_t kSegmentBytes = kSegmentFloats * sizeof(float);
constexpr int64_t kSegmentBudget = 640'000'000; // bytes: what the segments of one dispatch may take
constexpr int64_t kGroupRays = 64;             // local_size_x in trace.comp

// ─── Renderer implementation ─────────────────────────────────────────

Renderer::~Renderer() { shutdown(); }

bool Renderer::init() {
    glewExperimental = GL_TRUE;
    if (glewContextInit() != GLEW_OK) {
        std::cerr << "Failed to initialize GLEW\n";
        return false;
    }

    // Verify GL 4.3+
    GLint major, minor;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (major < 4 || (major == 4 && minor < 3)) {
        std::cerr << "OpenGL 4.3+ required (got " << major << "." << minor << ")\n";
        return false;
    }

    if (!create_fill_shader())
        return false;
    if (!create_pp_shader() || !glow_.init())
        return false;

    create_wavelength_lut();

    // Post-process VAO (fullscreen triangle via gl_VertexID)
    glGenVertexArrays(1, &pp_vao_);

    return hold(1, 1);
}

bool Renderer::hold(int width, int height) {
    glow_.release();
    denoiser_.release();
    delete_framebuffers();
    width_ = width;
    height_ = height;
    // Line space first: it is what a GPU refuses, and it says so before anything is allocated.
    if (!linespace_) linespace_ = std::make_unique<LineSpace>();
    if (!linespace_->init(width, height, profiling_) || !create_framebuffers()) {
        linespace_.reset();
        delete_framebuffers();
        width_ = height_ = 0; // holds nothing: any size asked for next is a new one
        return false;
    }
    clear();
    return true;
}

void Renderer::set_profiling(Profiling profiling) {
    if (profiling == profiling_) return;
    profiling_ = profiling;
    const int width = width_, height = height_;
    width_ = height_ = 0; // held again, with the deposit that counts or the one that does not
    if (width > 0 && height > 0) resize(width, height);
}

void Renderer::resize(int width, int height) {
    if (width == width_ && height == height_) return;
    glFinish();
    if (hold(width, height)) return;
    // Left with the smallest image, so that everything else goes on working.
    if (!hold(1, 1))
        throw std::runtime_error("Renderer: the GPU holds no image at all any more");
    throw std::runtime_error("Renderer: this GPU cannot hold an image of " + std::to_string(width) + " x " +
                             std::to_string(height) + " in line space");
}

void Renderer::shutdown() {
    uploaded_ = false;
    indexed_.reset();
    emitters_.clear();
    linespace_.reset();
    glow_.shutdown();
    denoiser_.shutdown();
    places_.drop();
    neon_.shutdown();
    measurer_.reset();
    fills_.drop();
    bodies_.drop();
    delete_framebuffers();

    auto del_prog = [](GLuint& p) {
        if (p) { glDeleteProgram(p); p = 0; }
    };
    for (auto& surfaces : trace_programs_)
        for (auto& variants : surfaces)
            for (auto& program : variants) {
                if (program) del_prog(*program);
                program.reset();
            }
    trace_program_ = 0;
    del_prog(fill_program_);
    del_prog(pp_program_);

    auto del_buf = [](GLuint& b) {
        if (b) { glDeleteBuffers(1, &b); b = 0; }
    };
    del_buf(aces_hues_);
    del_buf(circle_ssbo_);
    del_buf(segment_ssbo_);
    del_buf(conic_ssbo_);
    del_buf(run_ssbo_);
    del_buf(ellipse_ssbo_);
    del_buf(material_ssbo_);
    del_buf(region_ssbo_);
    del_buf(light_ssbo_);
    del_buf(light_shares_ssbo_);
    del_buf(spectral_lines_ssbo_);
    del_buf(output_ssbo_);
    del_buf(traced_count_buffer_);

    auto del_vao = [](GLuint& v) {
        if (v) { glDeleteVertexArrays(1, &v); v = 0; }
    };
    del_vao(pp_vao_);

    if (wavelength_lut_) {
        glDeleteTextures(1, &wavelength_lut_);
        wavelength_lut_ = 0;
    }
}

bool Renderer::create_framebuffers() {
    // Float accumulation texture
    glGenTextures(1, &float_texture_);
    glBindTexture(GL_TEXTURE_2D, float_texture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB32F,
                 width_, height_, 0, GL_RGB, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, float_texture_, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        std::cerr << "Float FBO incomplete\n";
        return false;
    }

    // Display texture (8-bit)
    glGenTextures(1, &display_texture_);
    glBindTexture(GL_TEXTURE_2D, display_texture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, width_, height_, 0, GL_RGB, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    float black[] = {0.0f, 0.0f, 0.0f, 1.0f};
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, black);

    glGenFramebuffers(1, &display_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, display_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, display_texture_, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        std::cerr << "Display FBO incomplete\n";
        return false;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return true;
}

// Accumulation and its resolve need the same range. Keep one multisample
// buffer shared by the two passes, in the format the current scene needs.
bool Renderer::create_inside_buffers(GLenum format) {
    for (InsideTarget* target : {&fill_target_, &bodies_target_}) {
        glGenTextures(1, &target->texture);
        glBindTexture(GL_TEXTURE_2D, target->texture);
        glTexImage2D(GL_TEXTURE_2D, 0, (GLint)format, width_, height_, 0, GL_RGB, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glGenFramebuffers(1, &target->fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, target->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target->texture, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            std::cerr << "Fill FBO incomplete\n";
            return false;
        }
    }

    // Multisample fill renderbuffer (4x MSAA for antialiased fill edges)
    glGenRenderbuffers(1, &fill_ms_rbo_);
    glBindRenderbuffer(GL_RENDERBUFFER, fill_ms_rbo_);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, format, width_, height_);

    glGenFramebuffers(1, &fill_ms_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fill_ms_fbo_);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, fill_ms_rbo_);
    glGenRenderbuffers(1, &fill_ms_stencil_);
    glBindRenderbuffer(GL_RENDERBUFFER, fill_ms_stencil_);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_STENCIL_INDEX8, width_, height_);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, fill_ms_stencil_);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        std::cerr << "Fill MSAA FBO incomplete\n";
        return false;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    inside_format_ = format;
    return true;
}

void Renderer::delete_framebuffers() {
    if (fbo_) { glDeleteFramebuffers(1, &fbo_); fbo_ = 0; }
    if (display_fbo_) { glDeleteFramebuffers(1, &display_fbo_); display_fbo_ = 0; }
    delete_inside_buffers();
    if (float_texture_) { glDeleteTextures(1, &float_texture_); float_texture_ = 0; }
    delete_places();
    if (display_texture_) { glDeleteTextures(1, &display_texture_); display_texture_ = 0; }
}

void Renderer::delete_places() {
    if (places_fbo_) glDeleteFramebuffers(1, &places_fbo_);
    if (places_texture_) glDeleteTextures(1, &places_texture_);
    if (places_stencil_) glDeleteRenderbuffers(1, &places_stencil_);
    places_fbo_ = places_texture_ = places_stencil_ = 0;
}

void Renderer::delete_inside_buffers() {
    inside_format_ = 0;
    for (InsideTarget* target : {&fill_target_, &bodies_target_}) {
        if (target->fbo) glDeleteFramebuffers(1, &target->fbo);
        if (target->texture) glDeleteTextures(1, &target->texture);
        *target = {};
    }
    if (fill_ms_fbo_) { glDeleteFramebuffers(1, &fill_ms_fbo_); fill_ms_fbo_ = 0; }
    if (fill_ms_rbo_) { glDeleteRenderbuffers(1, &fill_ms_rbo_); fill_ms_rbo_ = 0; }
    if (fill_ms_stencil_) { glDeleteRenderbuffers(1, &fill_ms_stencil_); fill_ms_stencil_ = 0; }
}

GLuint Renderer::trace_program(bool surfaces, bool single_word, Tracer variant) {
    auto& cached = trace_programs_[surfaces][single_word][static_cast<size_t>(variant)];
    if (cached) return *cached; // also remember a failed specialization

    std::string source = "#version 430 core\n";
    source += segment_define();
    source += surfaces ? "#define SURFACES true\n" : "#define SURFACES false\n";
    if (single_word) source += "#define SINGLE_REGION_WORD\n";
    if (variant == Tracer::Indexed) source += "#define RAY_INDEX\n";
    const bool single = variant == Tracer::SingleRun || variant == Tracer::SingleRunWithConics;
    if (single) source += "#define SINGLE_SEGMENT_RUN\n";
    if (variant == Tracer::SingleRun) source += "#define NO_CONICS\n";
    // Mesa's Intel compiler allocates registers worse for conics without the ellipse loop:
    // frames took 10 to 17 % longer on an Iris Xe than with the general tracer.
    const auto* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    const bool intel = vendor && std::string_view(vendor).starts_with("Intel");
    if (single && !(intel && variant == Tracer::SingleRunWithConics)) source += "#define NO_ELLIPSES\n";
    source += "#line 1\n";
    source += trace_comp;
    const GLuint program = build_gl_program({{GL_COMPUTE_SHADER, source}}, "trace.comp");
    cached = program;
    if (!program) return 0;

    const auto sobol = sobol_directions();
    glUseProgram(program);
    glUniform1uiv(glGetUniformLocation(program, "uSobol"), 128, sobol.data());
    glUseProgram(0);
    return program;
}

bool Renderer::create_fill_shader() {
    fill_program_ = build_gl_program({{GL_VERTEX_SHADER, fill_vert}, {GL_FRAGMENT_SHADER, fill_frag}}, "fill");
    if (!fill_program_) return false;
    fill_loc_bounds_min_ = glGetUniformLocation(fill_program_, "uBoundsMin");
    fill_loc_view_scale_ = glGetUniformLocation(fill_program_, "uViewScale");
    fill_loc_view_offset_ = glGetUniformLocation(fill_program_, "uViewOffset");
    fill_loc_resolution_ = glGetUniformLocation(fill_program_, "uResolution");
    return true;
}

bool Renderer::create_pp_shader() {
    pp_program_ = build_gl_program({{GL_VERTEX_SHADER, postprocess_vert}, {GL_FRAGMENT_SHADER, std::string(postprocess_frag) + aces2_glsl}}, "postprocess");
    if (!pp_program_) return false;
    const auto at = [&](const char* name) { return glGetUniformLocation(pp_program_, name); };
    pp_loc_ = {.light = at("uLight"), .to_light = at("uToLight"), .fill = at("uFill"), .any_fills = at("uAnyFills"),
               .bodies = at("uBodies"), .any_glows = at("uAnyGlows"), .exposure = at("uExposure"),
               .depth = at("uDepth"), .color = at("uColor"), .white = at("uWhite"), .white_softness = at("uWhiteSoftness"),
               .spread = at("uSpread"), .glow = at("uGlow"), .background = at("uBackground"), .opacity = at("uOpacity"),
               .excess = at("uExcess"), .zones = at("uZones"), .grade = at("uGrade"), .curve = at("uCurve"),
               .shadow_tone = at("uShadowTone"), .highlight_tone = at("uHighlightTone"),
               .style = at("uStyle"), .style_gain = at("uStyleGain")};

    static constexpr float hues[] = {
#include "aces2.inc"
    };
    static_assert(std::size(hues) == 362 * 5);
    glGenBuffers(1, &aces_hues_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, aces_hues_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(hues), hues, GL_STATIC_DRAW);
    return true;
}

void Renderer::create_wavelength_lut() {
    // Colour of each wavelength from 380 to 780 nm in white-normalised XYZ.
    std::vector<float> lut(401 * 3);
    for (int i = 0; i <= 400; ++i) {
        Vec3 c = wavelength_to_wxyz(380.0f + i);
        lut[i * 3 + 0] = c.r;
        lut[i * 3 + 1] = c.g;
        lut[i * 3 + 2] = c.b;
    }

    glGenTextures(1, &wavelength_lut_);
    glBindTexture(GL_TEXTURE_1D, wavelength_lut_);
    glTexImage1D(GL_TEXTURE_1D, 0, GL_RGB32F, 401, 0, GL_RGB, GL_FLOAT, lut.data());
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_1D, 0);
}

float Renderer::per_ray() const {
    return total_rays_ > 0 ? (float)(total_power_ * intensity_ * viewport_scale_ / (double)total_rays_) : 0.0f;
}

void Renderer::clear() { clear(1.0); }

void Renderer::clear(double room) {
    room_ = room;
    if (linespace_)
        linespace_->discard(room);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    total_rays_ = 0;
    denoised_at_.reset();
    last_trace_rays_ = 0;
}

// ─── Scene upload ────────────────────────────────────────────────────

template<class T>
static void upload(GLuint& ssbo, const std::vector<T>& data) {
    const size_t bytes = data.size() * sizeof(T);
    if (!ssbo) glGenBuffers(1, &ssbo);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
    glBufferData(GL_SHADER_STORAGE_BUFFER, std::max(bytes, (size_t)4), data.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

void Renderer::upload_scene(const Scene& scene, const Bounds& bounds, std::optional<Canvas> frame, RayGrid grid) {
    uploaded_ = false; // until all of it is there
    clear_gl_errors();
    GPUScene gpu(scene);
    num_circles_ = (int)gpu.circles.size();
    num_ellipses_ = (int)gpu.ellipses.size();
    num_runs_ = (int)gpu.runs.size();
    num_segment_runs_ = gpu.num_segment_runs;
    num_regions_ = gpu.num_regions;
    records_per_piece_ = gpu.records_per_piece;

    // A light, camera or material edit can leave all indexed primitives
    // unchanged. Only reuse a completed upload, and always refresh shading.
    const bool reuse = indexed_ && indexed_grid_ == grid && indexed_->same_primitives(gpu);
    if (!reuse) indexed_.reset();
    auto index = reuse ? std::vector<uint32_t>{} : gpu.ray_index(grid);
    Tracer variant = Tracer::General;
    if (num_ellipses_ == 0 && num_segment_runs_ == 1)
        variant = num_runs_ == 1 ? Tracer::SingleRun : Tracer::SingleRunWithConics;
    if (reuse || !index.empty()) variant = Tracer::Indexed;
    const bool single_word = num_regions_ <= 32;
    trace_program_ = trace_program(gpu.surfaces, single_word, variant);
    if (!trace_program_ && (single_word || variant != Tracer::General)) {
        indexed_.reset();
        index.clear();
        trace_program_ = trace_program(gpu.surfaces, false, Tracer::General);
    }
    if (!trace_program_) throw std::runtime_error("Renderer: the trace shader did not compile");

    if (!indexed_) {
        upload(circle_ssbo_, gpu.circles);
        upload(segment_ssbo_, gpu.segments);
        upload(conic_ssbo_, gpu.conics);
        upload(ellipse_ssbo_, gpu.ellipses);
        if (index.empty())
            upload(run_ssbo_, gpu.runs);
        else
            upload(run_ssbo_, index);
    }
    upload(material_ssbo_, gpu.materials);
    upload(region_ssbo_, gpu.regions);
    check_gl("Renderer: the GPU cannot hold the scene");

    if (!index.empty()) {
        indexed_.emplace(std::move(gpu));
        indexed_grid_ = grid;
    }
    emitters_ = std::move(gpu.emitters);
    upload_lights(scene, bounds, frame.value_or(Canvas{width_, height_}));
}

void Renderer::relight(const Scene& scene, const Bounds& bounds) {
    uploaded_ = false;
    clear_gl_errors();
    upload_lights(scene, bounds, {width_, height_});
}

void Renderer::upload_lights(const Scene& scene, const Bounds& bounds, Canvas frame) {
    const GPULighting gpu(scene, bounds, frame, emitters_);
    upload(light_ssbo_, gpu.lights);
    upload(light_shares_ssbo_, gpu.share_ends);
    upload(spectral_lines_ssbo_, gpu.spectral_lines);
    check_gl("Renderer: the GPU cannot hold the lights");
    num_lights_ = (int)gpu.lights.size();
    total_power_ = gpu.total_power;
    uploaded_ = true;
    set_view(bounds);
}

void Renderer::reframe(const Bounds& bounds) {
    if (bounds == last_upload_bounds_) return;
    set_view(bounds);
    draw_fills(bounds);
}

void Renderer::set_view(const Bounds& bounds) {
    auto vp = viewport_xform(bounds, width_, height_);
    viewport_scale_ = vp.scale;
    viewport_offset_x_ = vp.offset_x;
    viewport_offset_y_ = vp.offset_y;
    last_upload_bounds_ = bounds;
}

// ─── The insides of shapes ──────────────────────────────────────────

void Renderer::Insides::upload(const Scene& scene, const std::function<std::optional<Vec3>(const Shape&)>& color_of) {
    struct Vertex {
        float pos[2];
        float color[3];
    };
    std::vector<Vertex> vertices;

    // The inside of every closed shape, as a fan of triangles from one point of it:
    // about the centre of a circle or an ellipse, which covers it once, and for the
    // others from the first point of the outline that is traced to each of its
    // sides in turn. Such a fan of an outline that is not convex covers some places
    // more than once and some outside it; `draw_insides` tells them apart, sample by
    // sample, by whether an odd number of triangles cover it. No
    // outline is cut into triangles that fit. A curve is drawn as straight pieces
    // far shorter than a pixel of any image a shape fits in.
    constexpr int kAround = 512;
    constexpr int kPerCurve = 64;
    std::vector<std::vector<Vertex>> fans;
    // A pixel can hold all the bodies at once, or just one of four samples
    // of the faintest. Stay in the normal range of half floats in both cases.
    double most = 0.0;
    wide = false;
    const auto add = [&](const Shape& shape, const Transform2D& transform) {
        const std::optional<Vec3> color = color_of(shape);
        if (!color || !shape_is_closed(shape)) return;
        most += std::max({std::abs(color->r), std::abs(color->g), std::abs(color->b)});
        for (float c : {color->r, color->g, color->b})
            if (c != 0.0f && std::abs(c) < 4.0f * 0x1p-14f) wide = true;
        if (most > 65504.0) wide = true;
        const auto vertex = [&](Vec2 v) { return Vertex{{v.x, v.y}, {color->r, color->g, color->b}}; };
        const auto fan = [&](Vec2 center, Vec2 u, Vec2 v) {
            const auto at = [&](int i) {
                const float angle = TWO_PI * (float)i / (float)kAround;
                return center + u * cosf(angle) + v * sinf(angle);
            };
            for (int i = 0; i < kAround; ++i)
                for (Vec2 corner : {center, at(i), at(i + 1)}) vertices.push_back(vertex(corner));
        };
        std::visit(overloaded{
            [&](const Circle& c) { fan(c.center, {c.radius, 0.0f}, {0.0f, c.radius}); },
            [&](const Ellipse& e) {
                const Vec2 along{cosf(e.rotation), sinf(e.rotation)};
                fan(e.center, along * e.semi_a, Vec2{-along.y, along.x} * e.semi_b);
            },
            [&](const Outline& outline) {
                fans.emplace_back(); // of all its contours together: a hole's takes away the turn around it
                for (const std::vector<Vec2>& boundary : outline.flatten(kPerCurve))
                    for (size_t i = 1; i + 1 < boundary.size(); ++i)
                        for (Vec2 v : {boundary[0], boundary[i], boundary[i + 1]})
                            fans.back().push_back(vertex(v));
            },
        }, trace_shape(shape, transform));
    };
    for (const Shape& shape : scene.shapes)
        add(shape, {});
    for (const Group& group : scene.groups)
        for (const Shape& shape : group.shapes)
            add(shape, group.transform);

    once = (int)vertices.size();
    outlines.clear();
    for (const auto& fan : fans) {
        outlines.push_back({(int)vertices.size(), (int)fan.size()});
        vertices.insert(vertices.end(), fan.begin(), fan.end());
    }

    if (empty()) return;
    if (!vbo) glGenBuffers(1, &vbo);
    if (!vao) glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(Vertex), vertices.empty() ? nullptr : vertices.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)(2 * sizeof(float)));
    glBindVertexArray(0);
}

void Renderer::Insides::drop() {
    if (vbo) glDeleteBuffers(1, &vbo);
    if (vao) glDeleteVertexArrays(1, &vao);
    *this = {};
}

void Renderer::draw_insides(const Insides& insides, const Bounds& bounds, int width, int height) {
    glViewport(0, 0, width, height);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (insides.empty()) return;

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    const auto vp = viewport_xform(bounds, width, height);
    glUseProgram(fill_program_);
    glUniform2f(fill_loc_bounds_min_, bounds.min.x, bounds.min.y);
    glUniform2f(fill_loc_view_scale_, vp.scale, vp.scale);
    glUniform2f(fill_loc_view_offset_, vp.offset_x, vp.offset_y);
    glUniform2f(fill_loc_resolution_, (float)width, (float)height);

    glBindVertexArray(insides.vao);
    glDrawArrays(GL_TRIANGLES, 0, insides.once);

    // An outline: its fan first turns the stencil over with every triangle that covers a sample, and
    // leaves it set where the outline goes round an odd number of times: what a ray counts as inside
    // (trace.comp, "Media"). The fan drawn again then colours the samples where it is set, and puts
    // each back to 0 as it does: once, however many triangles cover it.
    if (!insides.outlines.empty()) {
        glEnable(GL_STENCIL_TEST);
        glClearStencil(0);
        glClear(GL_STENCIL_BUFFER_BIT);
        for (const auto& [first, count] : insides.outlines) {
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glStencilFunc(GL_ALWAYS, 0, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
            glDrawArrays(GL_TRIANGLES, first, count);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glStencilFunc(GL_NOTEQUAL, 0, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_ZERO);
            glDrawArrays(GL_TRIANGLES, first, count);
        }
        glDisable(GL_STENCIL_TEST);
    }
    glBindVertexArray(0);
    glDisable(GL_BLEND);
}

void Renderer::upload_fills(const Scene& scene, const Bounds& bounds, const TraceConfig& cfg) {
    const float intensity = cfg.intensity;
    const auto material = [&](const Shape& shape) -> const Material& {
        return resolve_material_id(shape_material_id(shape), scene.materials);
    };
    fills_.upload(scene, [&](const Shape& shape) -> std::optional<Vec3> {
        const Material& mat = material(shape);
        const Vec3 fill = mat.color * mat.fill;
        if (!(fill.r > 0.0f || fill.g > 0.0f || fill.b > 0.0f)) return std::nullopt;
        return fill;
    });
    std::map<const Material*, Vec3> glows;
    bodies_.upload(scene, [&](const Shape& shape) -> std::optional<Vec3> {
        const Material& mat = material(shape);
        if (!(mat.emission > 0.0f)) return std::nullopt;
        const auto [found, added] = glows.try_emplace(&mat);
        if (added) found->second = body_glow(mat) * intensity;
        return found->second;
    });
    neon_.upload(scene, intensity);
    places_.drop();
    denoising_ = cfg.denoise;
    denoised_at_.reset();
    if (denoising_) {
        // The powers of 55 modulo the prime 2039: 2038 bodies have a number each. Bodies that overlap add
        // up, so the numbers are in no order: a sum is then seldom the number of another.
        uint32_t number = 1;
        places_.upload(scene, [&](const Shape&) -> std::optional<Vec3> {
            number = number * 55 % 2039;
            return Vec3{(float)number, 0.0f, 0.0f};
        });
    }
    check_gl("Renderer: the GPU cannot hold the insides of the shapes");
    draw_fills(bounds);
}

void Renderer::hold_denoiser() {
    denoiser_.hold(width_, height_);
    hold_bodies();
}

void Renderer::hold_bodies() {
    if (places_fbo_) return;
    clear_gl_errors();
    glGenTextures(1, &places_texture_);
    glBindTexture(GL_TEXTURE_2D, places_texture_);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32F, width_, height_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenRenderbuffers(1, &places_stencil_);
    glBindRenderbuffer(GL_RENDERBUFFER, places_stencil_);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_STENCIL_INDEX8, width_, height_);
    glGenFramebuffers(1, &places_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, places_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, places_texture_, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, places_stencil_);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    try {
        check_gl("Renderer: the GPU cannot hold where the bodies are");
        if (!complete) throw std::runtime_error("Renderer: this GPU cannot draw where the bodies are");
    } catch (...) {
        delete_places(); // not held: the next to ask tries again
        throw;
    }
}

void Renderer::draw_bodies(const Bounds& bounds) {
    hold_bodies();
    glBindFramebuffer(GL_FRAMEBUFFER, places_fbo_);
    draw_insides(places_, bounds, width_, height_);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::denoise(float exposure) {
    flush_linespace();
    // As far as floats reach. Beyond, what a ray brings is far over white or nothing, whatever the exposure.
    const float ray = std::log2(per_ray());
    exposure = std::clamp(exposure, std::max(-126.0f, -60.0f - ray), std::min(126.0f, 60.0f - ray));
    if (denoised_at_ == exposure) return;
    draw_bodies(last_upload_bounds_);
    denoised_at_.reset(); // what there is is written over
    const float a_ray = per_ray() * std::exp2(exposure);
    std::array<float, 9> to_light;
    for (int i = 0; i < 9; ++i) to_light[i] = wxyz_to_rgb_matrix()[i] * a_ray;
    denoised_ = denoiser_.run(float_texture_, places_texture_, to_light, a_ray, width_, height_);
    denoised_at_ = exposure;
}

void Renderer::draw_fills(const Bounds& bounds) {
    // Keep targets across frames, but allocate and resolve only for scenes
    // with an interior. The display shader ignores stale or absent layers.
    if (fills_.empty() && bodies_.empty() && neon_.empty()) return;

    const GLenum format = fills_.wide || bodies_.wide || !neon_.empty() ? GL_RGB32F : GL_RGB16F;
    if (inside_format_ != format) {
        delete_inside_buffers();
        if (!create_inside_buffers(format)) throw std::runtime_error("Renderer: cannot allocate buffers for shape interiors");
    }
    const auto draw = [&](const Insides& insides, const InsideTarget& target) {
        // With 4x multisampling, then into the texture the display stage reads.
        glBindFramebuffer(GL_FRAMEBUFFER, fill_ms_fbo_);
        draw_insides(insides, bounds, width_, height_);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fill_ms_fbo_);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.fbo);
        glBlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    };
    if (!fills_.empty()) draw(fills_, fill_target_);
    if (!bodies_.empty()) draw(bodies_, bodies_target_); // read only when there are any
    if (!neon_.empty()) {
        glBindFramebuffer(GL_FRAMEBUFFER, bodies_target_.fbo);
        if (bodies_.empty()) {
            constexpr GLfloat black[4]{};
            glClearBufferfv(GL_COLOR, 0, black);
        }
        neon_.draw(bounds, width_, height_);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
}

std::vector<uint8_t> Renderer::region(const Scene& scene, const Bounds& bounds, int width, int height,
                                      const std::function<bool(const Shape&)>& wanted) {
    GLuint fbo = 0, buffers[2] = {0, 0};
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(2, buffers);
    glBindRenderbuffer(GL_RENDERBUFFER, buffers[0]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_R8, width, height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, buffers[0]);
    glBindRenderbuffer(GL_RENDERBUFFER, buffers[1]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_STENCIL_INDEX8, width, height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, buffers[1]);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;

    std::vector<uint8_t> mask;
    if (complete) {
        Insides insides;
        insides.upload(scene, [&](const Shape& shape) {
            return wanted(shape) ? std::optional<Vec3>{Vec3{1.0f, 1.0f, 1.0f}} : std::nullopt;
        });
        draw_insides(insides, bounds, width, height);
        insides.drop();
        mask.resize((size_t)width * (size_t)height);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, width, height, GL_RED, GL_UNSIGNED_BYTE, mask.data()); // drawn top row first
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(2, buffers);
    if (!complete) throw std::runtime_error("Renderer: this GPU cannot draw a region of that size");
    return mask;
}

// ─── GPU trace + draw ────────────────────────────────────────────────

int64_t Renderer::most_rays(int depth) const {
    GLint64 block = 0;
    GLint groups = 0;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &block);
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &groups);
    const int64_t segments = std::min<int64_t>(block, kSegmentBudget) / (int64_t)kSegmentBytes;
    const int64_t rays = std::min(segments / ((int64_t)depth * records_per_piece_), groups * kGroupRays);
    if (rays < 1) throw std::invalid_argument("Renderer: the path of one ray of that depth is more than is traced at once");
    return rays;
}

void Renderer::trace_and_draw(const TraceConfig& cfg, int64_t rays) {
    trace(cfg, rays);
    if (!linespace_)
        throw std::runtime_error("Renderer: this GPU cannot hold an image of " + std::to_string(width_) + " x " +
                                 std::to_string(height_) + " in line space");
    if (linespace_->must_resolve_before(rays))
        linespace_->resolve(fbo_);
    const LineSpace::View view{last_upload_bounds_.min.x, last_upload_bounds_.min.y, viewport_scale_,
                               viewport_offset_x_, viewport_offset_y_};
    linespace_->deposit(output_ssbo_, traced_count_buffer_, last_trace_capacity_, view, rays);
}

void Renderer::read_segments(std::vector<float>& out) {
    if (last_trace_rays_ <= 0) return;
    finish();
    uint32_t traced = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, traced_count_buffer_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(traced), &traced);
    const size_t count = std::min<size_t>(traced, last_trace_capacity_), before = out.size();
    out.resize(before + count * kSegmentFloats);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, output_ssbo_);
    if (count > 0)
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, (GLsizeiptr)(count * kSegmentBytes), out.data() + before);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

void Renderer::trace(const TraceConfig& cfg, int64_t rays) {
    if (!uploaded_) throw std::logic_error("Renderer: no scene has been uploaded");
    if (rays < 1 || rays > most_rays(cfg.depth)) throw std::logic_error("Renderer: that many rays are not traced at once");
    if (!std::isfinite((float)(total_power_ * cfg.intensity)))
        throw std::invalid_argument("Renderer: the lights are too bright together");
    const size_t max_segs = (size_t)rays * (size_t)cfg.depth * (size_t)records_per_piece_;
    clear_gl_errors();

    // Reallocate output SSBO if needed
    if (max_segs > max_output_segments_) {
        max_output_segments_ = 0; // what was there is gone, whether or not there is room for what is to come
        if (!output_ssbo_) glGenBuffers(1, &output_ssbo_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, output_ssbo_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(max_segs * kSegmentBytes), nullptr, GL_DYNAMIC_COPY);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        check_gl("Renderer: the GPU cannot hold the paths of the rays");
        max_output_segments_ = max_segs;
    }

    // The tracer counts the segments it writes, from none.
    const uint32_t none = 0;
    if (!traced_count_buffer_) {
        glGenBuffers(1, &traced_count_buffer_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, traced_count_buffer_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(none), nullptr, GL_DYNAMIC_COPY);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, traced_count_buffer_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(none), &none);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

    // Nothing outside this world rectangle is recorded: the visible part of
    // the canvas plus a border when clipping to the view, otherwise a region
    // far larger than the view so that the segments can be drawn from other
    // cameras.
    const Bounds& view = last_upload_bounds_;
    const float scale = viewport_scale_;
    float clip[4];
    if (clip_to_view_) {
        constexpr float kBorderPx = 4.0f;
        clip[0] = view.min.x + (-kBorderPx - viewport_offset_x_) / scale;
        clip[1] = view.min.y + (-kBorderPx - viewport_offset_y_) / scale;
        clip[2] = view.min.x + ((float)width_ + kBorderPx - viewport_offset_x_) / scale;
        clip[3] = view.min.y + ((float)height_ + kBorderPx - viewport_offset_y_) / scale;
    } else {
        const float reach = 100.0f * std::max({view.max.x - view.min.x, view.max.y - view.min.y, 1e-3f});
        clip[0] = view.min.x - reach;
        clip[1] = view.min.y - reach;
        clip[2] = view.max.x + reach;
        clip[3] = view.max.y + reach;
    }

    const GLuint program = trace_program_;
    glUseProgram(program);
    const auto uniform = [program](const char* name) { return glGetUniformLocation(program, name); };
    glUniform1ui(uniform("uNumCircles"), num_circles_);
    glUniform1ui(uniform("uNumSegmentRuns"), num_segment_runs_);
    glUniform1ui(uniform("uNumRuns"), num_runs_);
    glUniform1ui(uniform("uNumRegions"), num_regions_);
    glUniform1ui(uniform("uNumEllipses"), num_ellipses_);
    glUniform1ui(uniform("uNumLights"), num_lights_);
    glUniform1ui(uniform("uRayCount"), (GLuint)rays);
    glUniform1ui(uniform("uRayBase"), (GLuint)(total_rays_ & 0xFFFFFFFFll));
    glUniform1ui(uniform("uSeed"), trace_seed(cfg));
    glUniform1ui(uniform("uMaxDepth"), cfg.depth);
    glUniform1ui(uniform("uMaxSegments"), (GLuint)max_segs);
    glUniform4fv(uniform("uClip"), 1, clip);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_1D, wavelength_lut_);
    glUniform1i(uniform("uSpectrumLUT"), 0);

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, circle_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, segment_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, light_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, output_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, traced_count_buffer_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, light_shares_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, conic_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, ellipse_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, material_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, run_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, region_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, spectral_lines_ssbo_);

    last_trace_rays_ = 0;
    glDispatchCompute((GLuint)((rays + kGroupRays - 1) / kGroupRays), 1, 1);
    check_gl("Renderer: the GPU did not trace"); // before the rays are counted
    last_trace_rays_ = rays;
    total_rays_ += rays;
    denoised_at_.reset();
    intensity_ = cfg.intensity;

    // What was traced is read next, by the deposit or by read_segments, and the count is set back.
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);

    last_trace_capacity_ = max_segs;
}

void Renderer::finish() {
    glFinish();
    if ((GLEW_VERSION_4_5 || GLEW_KHR_robustness) && glGetGraphicsResetStatus() != GL_NO_ERROR)
        throw std::runtime_error("Renderer: the GPU reset the rendering context; the frame is lost");
}

void Renderer::flush_linespace() {
    if (linespace_ && linespace_->pending())
        linespace_->resolve(fbo_);
}

bool Renderer::settle() {
    flush_linespace();
    if (!linespace_ || !linespace_->overflowed()) return true;
    // With this much room a unit of light is one step of the slots' numbers at most: there is no more to gain.
    if (room_ > 1e4) throw std::runtime_error("Renderer: too much light in one place to add up");
    clear(4.0 * room_);
    return false;
}

// ─── The display stage ───────────────────────────────────────────────

void Renderer::update_display(const Look& look, float frame_height) {
    flush_linespace();
    const bool clean = denoising_ && per_ray() > 0.0f; // without light there is no noise
    if (clean) denoise(look.exposure);
    clear_gl_errors();
    glUseProgram(pp_program_);
    // What has accumulated in a pixel grows with the rays traced and falls with the pixels per
    // world unit (a smaller pixel catches less of a ray). per_ray() takes both out, and gives each
    // ray its part of the lights' power.
    float to_light[9];
    for (int i = 0; i < 9; ++i) to_light[i] = clean ? (i % 4 ? 0.0f : std::exp2(-*denoised_at_)) : wxyz_to_rgb_matrix()[i] * per_ray();
    glUniformMatrix3fv(pp_loc_.to_light, 1, GL_TRUE, to_light); // row-major here, column-major in GL
    const Vec3 gain = exposure_gain(look);
    glUniform3f(pp_loc_.exposure, gain.r, gain.g, gain.b);
    glUniform2f(pp_loc_.zones, look.shadows, look.highlights);
    float bend = 0;
    for (int i = 0; i < 3; ++i) bend = std::max(bend, std::abs(look.curve[i] - Look{}.curve[i]));
    glUniform2f(pp_loc_.grade, 4 * bend, std::hypot(look.warmth, look.tint));
    if (bend > 0) glUniform4fv(pp_loc_.curve, 4, curve_segments(look).data());
    const auto tone = [](GLint location, Vec2 point) {
        const Vec3 c = wheel_color(point);
        const float grey = luminance(c);
        glUniform3f(location, c.r - grey, c.g - grey, c.b - grey);
    };
    tone(pp_loc_.shadow_tone, look.shadow_tone);
    tone(pp_loc_.highlight_tone, look.highlight_tone);
    glUniform1i(pp_loc_.style, static_cast<int>(look.style));
    glUniform1f(pp_loc_.style_gain, style_gain(look.style));
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, aces_hues_);
    glUniform1f(pp_loc_.depth, look.depth);
    glUniform1f(pp_loc_.color, look.color);
    glUniform1f(pp_loc_.white, look.white);
    glUniform1f(pp_loc_.white_softness, look.white_softness);
    glUniform3fv(pp_loc_.background, 1, look.background.data());
    glUniform1f(pp_loc_.opacity, look.opacity);
    glUniform1fv(pp_loc_.glow, Glow::kCount, Glow::weights(look).data());
    glUniform1i(pp_loc_.light, 0);
    glUniform1i(pp_loc_.fill, 1);
    glUniform1i(pp_loc_.bodies, 2);
    glUniform1i(pp_loc_.any_fills, !fills_.empty());
    glUniform1i(pp_loc_.any_glows, !bodies_.empty() || !neon_.empty());
    constexpr int kFirstSpread = 3;
    std::array<GLint, Glow::kCount> units;
    std::iota(units.begin(), units.end(), kFirstSpread);
    glUniform1iv(pp_loc_.spread, Glow::kCount, units.data());

    glDisable(GL_BLEND);
    const auto draw = [&](bool excess) {
        glUseProgram(pp_program_);
        glUniform1i(pp_loc_.excess, excess);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, clean ? denoised_ : float_texture_);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, fill_target_.texture);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, bodies_target_.texture);
        glBindVertexArray(pp_vao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
    };
    if (look.glow > 0.0f) {
        glow_.begin(width_, height_);
        draw(true);
        glow_.spread(frame_height > 0.0f ? frame_height : (float)height_);
        glow_.bind(kFirstSpread);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, display_fbo_);
    glViewport(0, 0, width_, height_);
    draw(false);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glActiveTexture(GL_TEXTURE0);
}

// Flip RGB8 row order in place (OpenGL bottom-up → top-left-origin).
static void flip_rgb8_rows(uint8_t* data, int width, int height) {
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 3u;
    for (int y = 0; y < height / 2; ++y) {
        uint8_t* top = data + static_cast<std::size_t>(y) * row_bytes;
        uint8_t* bot = data + static_cast<std::size_t>(height - 1 - y) * row_bytes;
        std::swap_ranges(top, top + row_bytes, bot);
    }
}

void Renderer::read_pixels(std::vector<uint8_t>& out_rgb, const Look& look, float frame_height) {
    update_display(look, frame_height);
    out_rgb.resize(width_ * height_ * 3);
    glBindFramebuffer(GL_FRAMEBUFFER, display_fbo_);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width_, height_, GL_RGB, GL_UNSIGNED_BYTE, out_rgb.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    flip_rgb8_rows(out_rgb.data(), width_, height_);
}

void Renderer::read_denoiser_input(std::vector<float>& bodies, float& a_ray) {
    if (!denoising_) throw std::invalid_argument("Renderer: this light was not traced to be denoised");
    draw_bodies(last_upload_bounds_);
    bodies.resize((size_t)width_ * (size_t)height_);
    glBindTexture(GL_TEXTURE_2D, places_texture_);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_FLOAT, bodies.data());
    for (float& body : bodies) body = std::fmod(body, 2048.0f); // as denoise.comp takes them
    a_ray = per_ray();
}

void Renderer::read_light(std::vector<float>& out_rgb, std::optional<float> exposure) {
    flush_linespace();
    const size_t pixels = (size_t)width_ * (size_t)height_;
    if (exposure && !denoising_) throw std::invalid_argument("Renderer: this light was not traced to be denoised");
    if (exposure && per_ray() > 0.0f) {
        denoise(*exposure);
        out_rgb.resize(pixels * 3);
        glBindTexture(GL_TEXTURE_2D, denoised_);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGB, GL_FLOAT, out_rgb.data());
        const float scale = std::exp2(-*denoised_at_);
        for (float& v : out_rgb) v *= scale;
        return;
    }
    std::vector<float> raw(pixels * 3);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width_, height_, GL_RGB, GL_FLOAT, raw.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    const float per_ray = this->per_ray();
    const float* m = wxyz_to_rgb_matrix();
    out_rgb.resize(pixels * 3);
    for (int y = 0; y < height_; ++y) {
        // The accumulation buffer holds the image's top row first (the display stage and the
        // readback of its pixels each turn it over).
        const float* src = raw.data() + (size_t)y * (size_t)width_ * 3;
        float* dst = out_rgb.data() + (size_t)y * (size_t)width_ * 3;
        for (int x = 0; x < width_; ++x, src += 3, dst += 3)
            for (int c = 0; c < 3; ++c)
                dst[c] = (m[3 * c] * src[0] + m[3 * c + 1] * src[1] + m[3 * c + 2] * src[2]) * per_ray;
    }
}

Measures Renderer::measure(const MeasureRequest& request) {
    if (!measurer_) measurer_ = std::make_unique<Measurer>();
    return measurer_->measure(display_texture_, width_, height_, request);
}
