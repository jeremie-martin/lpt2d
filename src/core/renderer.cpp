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
#include <chrono>
#include <cmath>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <string>
#include <string_view>
#include <stdexcept>
#include <utility>
#include <variant>

Sampling parse_sampling(std::string_view name) {
    if (name == "standard") return Sampling::Standard;
    if (name == "weighted") return Sampling::Weighted;
    throw std::invalid_argument("unknown sampling method '" + std::string(name) + "'");
}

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

// Direction numbers of Sobol dimensions 2 to 12 (Joe & Kuo). The first
// dimension is bit reversal. Interleave each set for one lookup per set bit.
struct SobolDimension {
    int degree;
    uint32_t coeffs;
    uint32_t m[5];
};

template<size_t N>
static constexpr auto sobol_directions(const SobolDimension (&dims)[N]) {
    std::array<uint32_t, 32 * N> out{};
    for (size_t d = 0; d < N; ++d) {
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
            out[N * k + d] = m[k] << (31 - k);
    }
    return out;
}

constexpr int64_t kTraceBytes = 640'000'000; // one segment buffer or the full uncompressed pilot
constexpr int64_t kGroupRays = 64;             // local_size_x in trace.comp
// Allow at most four times the traversal of a full 16M-record batch.
// Storage estimates cannot limit work on invisible paths or after the
// output buffer fills. Every extra child can replay the entire prefix.
constexpr int64_t kMaxTraceSteps = 64'000'000;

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

    limits_ = ComputeLimits::current();
    limits_.require_storage(12, "The tracer");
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
    trace_ms_ = 0.0;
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
    lighting_.reset();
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
    for (auto& [key, program] : trace_programs_) del_prog(program);
    trace_programs_.clear();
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
    output_.release();
    branches_.release();
    clear_ears();
    del_buf(traced_count_buffer_);

    auto del_vao = [](GLuint& v) {
        if (v) { glDeleteVertexArrays(1, &v); v = 0; }
    };
    del_vao(pp_vao_);

    if (wavelength_lut_) {
        glDeleteTextures(1, &wavelength_lut_);
        wavelength_lut_ = 0;
    }
    if (wavelength_quantiles_) {
        glDeleteTextures(1, &wavelength_quantiles_);
        wavelength_quantiles_ = 0;
    }
}

bool Renderer::Target::create(int width, int height, GLenum format) {
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, (GLint)format, width, height, 0, GL_RGB, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

void Renderer::Target::drop() {
    if (fbo) glDeleteFramebuffers(1, &fbo);
    if (texture) glDeleteTextures(1, &texture);
    *this = {};
}

bool Renderer::create_framebuffers() {
    if (!light_.create(width_, height_)) {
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
    if (!fill_target_.create(width_, height_, format) || !bodies_target_.create(width_, height_, format)) {
        std::cerr << "Fill FBO incomplete\n";
        return false;
    }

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
    light_.drop();
    preview_.drop();
    if (display_fbo_) { glDeleteFramebuffers(1, &display_fbo_); display_fbo_ = 0; }
    if (readback_) { glDeleteRenderbuffers(1, &readback_); readback_ = 0; }
    delete_inside_buffers();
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
    fill_target_.drop();
    bodies_target_.drop();
    if (fill_ms_fbo_) { glDeleteFramebuffers(1, &fill_ms_fbo_); fill_ms_fbo_ = 0; }
    if (fill_ms_rbo_) { glDeleteRenderbuffers(1, &fill_ms_rbo_); fill_ms_rbo_ = 0; }
    if (fill_ms_stencil_) { glDeleteRenderbuffers(1, &fill_ms_stencil_); fill_ms_stencil_ = 0; }
}

GLuint Renderer::trace_program(TraceKey key) {
    if (auto it = trace_programs_.find(key); it != trace_programs_.end()) return it->second;

    const auto [format, variant, pass, surfaces, single_word, dispersive] = key;
    std::string source = "#version 430 core\n";
    if (sampling_ == Sampling::Weighted) source += "#define WEIGHTED_SAMPLING\n";
    source += segment_defines(format);
    source += surfaces ? "#define SURFACES true\n" : "#define SURFACES false\n";
    source += dispersive ? "#define DISPERSION true\n" : "#define DISPERSION false\n";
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
    if (pass == EarsPass::Full) {
        source += "#define FULL_CONTINUATION\n";
    } else if (pass != EarsPass::Off) {
        if (pass == EarsPass::Pilot) source += "#define EARS_PILOT\n";
        if (pass == EarsPass::Split) source += "#define EARS_SPLIT\n";
        source += "#define EARS_CHILDREN " + std::to_string(ears::kChildren) + "\n";
        source += ears_glsl;
    }
    source += discrete_glsl;
    source += "#line 1 1\n";
    source += trace_scene_glsl;
    source += "#line 1 0\n";
    source += trace_comp;
    const GLuint program = build_gl_program({{GL_COMPUTE_SHADER, source}}, "trace.comp");
    trace_programs_.emplace(key, program); // also remember a failed specialization
    if (!program) return 0;

    static constexpr auto primary = sobol_directions({
        {1, 0, {1}}, {2, 1, {1, 3}}, {3, 1, {1, 3, 1}}, {3, 2, {1, 1, 1}},
    });
    static constexpr auto scatter = sobol_directions({
        {4, 1, {1, 1, 3, 3}}, {4, 4, {1, 3, 5, 13}},
        {5, 2, {1, 1, 5, 5, 17}}, {5, 4, {1, 1, 5, 5, 5}},
    });
    static constexpr auto absorption = sobol_directions({
        {5, 7, {1, 1, 7, 11, 19}}, {5, 11, {1, 1, 5, 1, 1}},
    });
    glUseProgram(program);
    glUniform4uiv(glGetUniformLocation(program, "uSobol"), 32, primary.data());
    if (sampling_ == Sampling::Weighted)
        glUniform4uiv(glGetUniformLocation(program, "uScatter"), 32, scatter.data());
    if (format == SegmentFormat::Packet)
        glUniform2uiv(glGetUniformLocation(program, "uAbsorption"), 32, absorption.data());
    if (pass == EarsPass::Roulette || pass == EarsPass::Split) {
        static constexpr auto lifetime = sobol_directions({{5, 13, {1, 1, 1, 3, 11}}});
        glUniform1uiv(glGetUniformLocation(program, "uLifetime"), 32, lifetime.data());
        glUniform1f(glGetUniformLocation(program, "uMinReach"), ears::kMinReach);
    }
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
    fill_loc_color_ = glGetUniformLocation(fill_program_, "uColor");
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

// A common proposal for full-spectrum lights. The square root tempers the
// preference for wavelengths with a strong display response. Mix in 5%
// uniform sampling to cover the tails even under very selective filters.
static auto wavelength_quantiles() {
    std::array<double, 401> cdf{};
    for (int i = 0; i < 400; ++i) {
        const Vec3 v = wavelength_to_rgb(380.5f + i);
        const double magnitude = std::sqrt(v.r * v.r + v.g * v.g + v.b * v.b);
        cdf[i + 1] = cdf[i] + std::sqrt(magnitude);
    }
    const double total = cdf.back();
    for (int i = 0; i <= 400; ++i)
        cdf[i] = 0.95 * cdf[i] / total + 0.05 * i / 400.0;

    // Store the four quartiles side by side. Two adjacent texels delimit
    // four equiprobable intervals for a ray, one from each quartile.
    constexpr int n = 256;
    std::array<std::array<float, 4>, n + 1> edges{};
    for (int i = 0; i <= n; ++i) {
        for (int j = 0; j < 4; ++j) {
            const double u = (i + j * n) / (4.0 * n);
            const int k = int(std::lower_bound(cdf.begin() + 1, cdf.end() - 1, u) - cdf.begin()) - 1;
            edges[i][j] = float(380 + k + (u - cdf[k]) / (cdf[k + 1] - cdf[k]));
        }
    }
    return edges;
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
    if (sampling_ == Sampling::Weighted) {
        static const auto edges = wavelength_quantiles();
        glGenTextures(1, &wavelength_quantiles_);
        glBindTexture(GL_TEXTURE_1D, wavelength_quantiles_);
        glTexImage1D(GL_TEXTURE_1D, 0, GL_RGBA32F, edges.size(), 0, GL_RGBA, GL_FLOAT, edges.data());
        glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glBindTexture(GL_TEXTURE_1D, 0);
}

float Renderer::per_ray() const {
    return total_rays_ > 0 ? (float)(total_power_ * intensity_ * viewport_scale_ / (double)total_rays_) : 0.0f;
}

void Renderer::clear() { clear(1.0); }

void Renderer::clear(double room) {
    room_ = room;
    preview_current_ = false;
    if (linespace_)
        linespace_->discard(room);
    glBindFramebuffer(GL_FRAMEBUFFER, light_.fbo);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    total_rays_ = 0;
    frame_records_ = 0;
    reserve_full_paths_ = false;
    denoised_at_.reset();
}

// ─── Scene upload ────────────────────────────────────────────────────

template<class Container>
static void upload(GLuint& ssbo, const Container& data) {
    const size_t bytes = data.size() * sizeof(*data.data());
    if (!ssbo) glGenBuffers(1, &ssbo);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
    glBufferData(GL_SHADER_STORAGE_BUFFER, std::max<size_t>(bytes, 4), bytes ? data.data() : nullptr, GL_STATIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

void Renderer::clear_ears() {
    uploaded_ = false;
    if (policy_.table) glDeleteBuffers(1, &policy_.table);
    policy_ = {};
    records_per_ray_ = 0;
}

void Renderer::set_ears(const ears::Policy& policy) {
    if (sampling_ != Sampling::Weighted) throw std::invalid_argument("EARS requires weighted sampling");
    policy.validate();
    if (policy.mode == ears::Mode::Full || policy.mode == ears::Mode::Weighted) {
        clear_ears();
        if (policy.mode == ears::Mode::Full) policy_.pass = EarsPass::Full;
        records_per_ray_ = policy.records;
        return;
    }
    if (policy.mode == ears::Mode::Split)
        limits_.require_storage(14, "EARS splitting");
    else
        limits_.require_storage(13, "EARS roulette");
    TraceBuffer table;
    upload(table.id, policy.rates);
    check_gl("Renderer: could not upload EARS policy");
    uploaded_ = false;
    std::swap(policy_.table, table.id);
    records_per_ray_ = policy.records;
    policy_.pass = policy.mode == ears::Mode::Split ? EarsPass::Split : EarsPass::Roulette;
    policy_.reserve_all_children = false;
}

ears::Pilot Renderer::trace_pilot(const Shot& shot, const Bounds& bounds, const TraceConfig& cfg, int rays, uint32_t seed) {
    if (sampling_ != Sampling::Weighted)
        throw std::invalid_argument("EARS requires weighted sampling");
    const auto limit = trace_limit(cfg.depth, EarsPass::Pilot);
    // Limit the whole fit independently of what fits in a single GPU block.
    constexpr int64_t max_slots = kTraceBytes / sizeof(ears::Step);
    if (rays < 1 || int64_t(rays) * cfg.depth > max_slots)
        throw std::invalid_argument("EARS pilot exceeds the trace budget");
    upload_scene(shot.scene, bounds, shot.canvas, ray_grid(shot.trace.rays), Output::Pilot);
    ears::Pilot pilot;

    // A path owns one row. Stage at most 4 MiB at once (or a single
    // longer path) and discard unused tails as each batch arrives.
    constexpr int slots = (4 << 20) / sizeof(ears::Step);
    const int rows = std::clamp(slots / cfg.depth, 1, std::min(rays, int(limit.rays)));
    const size_t count = size_t(rows) * cfg.depth;
    auto steps = std::make_unique_for_overwrite<ears::Step[]>(count);
    TraceBuffer buffer;
    buffer.reserve(count * sizeof(ears::Step), GL_STREAM_READ);
    for (int first = 0; first < rays; first += rows) {
        const int batch = std::min(rows, rays - first);
        const size_t n = size_t(batch) * cfg.depth;
        const auto bytes = GLsizeiptr(n * sizeof(ears::Step));
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer.id);
        glClearBufferSubData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, 0, bytes, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
        check_gl("Renderer: could not initialize EARS pilot");
        const PilotBatch output{buffer.id, GLuint(first), 0xf8676c85u ^ seed};
        trace(cfg, batch, limit, &output);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer.id);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, bytes, steps.get());
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        check_gl("Renderer: could not read EARS pilot");
        pilot.append({steps.get(), n}, cfg.depth);
    }
    uploaded_ = false;
    return pilot;
}

void Renderer::upload_scene(const Scene& scene, const Bounds& bounds, std::optional<Canvas> frame,
                            RayGrid grid, Output output) {
    uploaded_ = false; // until all of it is there
    clear_gl_errors();
    GPUScene gpu(scene);
    num_circles_ = (int)gpu.circles.size();
    num_ellipses_ = (int)gpu.ellipses.size();
    num_runs_ = (int)gpu.runs.size();
    num_segment_runs_ = gpu.num_segment_runs;
    num_regions_ = gpu.num_regions;
    segment_format_ = SegmentFormat::Exponential;
    ears_pass_ = output == Output::Pilot ? EarsPass::Pilot : policy_.pass;
    trace_canvas_ = output == Output::Image ? std::nullopt : frame;
    records_per_piece_ = gpu.records_per_piece;
    if (ears_pass_ == EarsPass::Pilot) {
        records_per_piece_ = 1; // one observation, irrespective of how a fade will be drawn
    } else if (output == Output::Paths) {
        segment_format_ = SegmentFormat::Paths;
    } else if (sampling_ == Sampling::Weighted && gpu.records_per_piece > 1) {
        segment_format_ = SegmentFormat::Packet;
        records_per_piece_ = 1;
    }

    // A light, camera or material edit can leave all indexed primitives
    // unchanged. Only reuse a completed upload, and always refresh shading.
    const bool reuse = indexed_ && indexed_grid_ == grid && indexed_->same_primitives(gpu);
    if (!reuse) indexed_.reset();
    auto index = reuse ? std::vector<uint32_t>{} : gpu.ray_index(grid);
    Tracer variant = Tracer::General;
    if (num_ellipses_ == 0 && num_segment_runs_ == 1)
        variant = num_runs_ == 1 ? Tracer::SingleRun : Tracer::SingleRunWithConics;
    if (reuse || !index.empty()) variant = Tracer::Indexed;
    const TraceKey chosen{segment_format_, variant, ears_pass_, gpu.surfaces, num_regions_ <= 32, gpu.dispersive};
    const TraceKey general{segment_format_, Tracer::General, ears_pass_, gpu.surfaces, false, true};
    trace_program_ = trace_program(chosen);
    if (!trace_program_ && chosen != general) {
        indexed_.reset();
        index.clear();
        trace_program_ = trace_program(general);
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
    lighting_.reset();
    upload_lights(scene, bounds, frame.value_or(Canvas{width_, height_}));
}

bool Renderer::upload_lights(const Scene& scene, const Bounds& bounds, Canvas frame) {
    GPULighting gpu(scene, bounds, frame, emitters_);
    const bool unchanged = lighting_ && lighting_->same_distribution(gpu);
    if (unchanged)
        total_power_ = gpu.total_power;
    else
        set_lights(gpu, 0);
    lighting_ = std::move(gpu);
    uploaded_ = true;
    set_view(bounds);
    return unchanged;
}

void Renderer::set_lights(const GPULighting& gpu, uint32_t stream) {
    upload(light_ssbo_, gpu.lights);
    upload(light_shares_ssbo_, gpu.shares);
    upload(spectral_lines_ssbo_, gpu.spectral_lines);
    check_gl("Renderer: the GPU cannot hold the lights");
    num_lights_ = (int)gpu.lights.size();
    total_power_ = gpu.total_power;
    light_stream_ = stream;
    width_per_radian_ = gpu.width_per_radian;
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
    struct Disk {
        Vec2 center, u, v;
        Vec3 color;
    };
    rounds.clear();
    outlines.clear();
    std::vector<Disk> disks;
    std::vector<Vec2> vertices;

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
        const auto fan = [&](Vec2 center, Vec2 u, Vec2 v) { disks.push_back({center, u, v, *color}); };
        std::visit(overloaded{
            [&](const Circle& c) { fan(c.center, {c.radius, 0.0f}, {0.0f, c.radius}); },
            [&](const Ellipse& e) {
                const Vec2 along{cosf(e.rotation), sinf(e.rotation)};
                fan(e.center, along * e.semi_a, Vec2{-along.y, along.x} * e.semi_b);
            },
            [&](const Outline& outline) {
                auto& contours = outlines.emplace_back();
                for (const auto& boundary : outline.flatten(kPerCurve)) {
                    contours.push_back({(int)vertices.size(), (int)boundary.size(), *color});
                    vertices.insert(vertices.end(), boundary.begin(), boundary.end());
                }
            },
        }, trace_shape(shape, transform));
    };
    for (const Shape& shape : scene.shapes)
        add(shape, {});
    for (const Group& group : scene.groups)
        for (const Shape& shape : group.shapes)
            add(shape, group.transform);

    // Build the large, regular fans together, allocating their vertices once.
    // Sample the directions at run time, including the angle at the far
    // end of the last triangle. Constant folding can round them differently.
    static const auto circle = [] {
        std::vector<Vec2> directions(kAround + 1);
        for (int i = 0; i <= kAround; ++i) {
            const float angle = TWO_PI * (float)i / (float)kAround;
            directions[i] = {cosf(angle), sinf(angle)};
        }
        return directions;
    }();
    rounds.reserve(disks.size());
    size_t first = vertices.size();
    vertices.resize(first + disks.size() * (kAround + 2));
    for (const Disk& d : disks) {
        rounds.push_back({(int)first, kAround + 2, d.color});
        vertices[first++] = d.center;
        for (Vec2 p : circle)
            vertices[first++] = d.center + d.u * p.x + d.v * p.y;
    }

    if (empty()) return;
    if (!vbo) glGenBuffers(1, &vbo);
    if (!vao) glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(Vec2), vertices.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vec2), nullptr);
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
    const auto draw = [&](const Insides::Fan& fan) {
        glUniform3f(fill_loc_color_, fan.color.r, fan.color.g, fan.color.b);
        glDrawArrays(GL_TRIANGLE_FAN, fan.first, fan.count);
    };
    for (const auto& disk : insides.rounds) draw(disk);

    // Turn the stencil over for each triangle that covers a sample, across
    // all contours of an outline together so holes subtract. Odd coverage
    // is inside, as in trace.comp. Draw again, colouring each such sample
    // once and putting it back to zero.
    if (!insides.outlines.empty()) {
        glEnable(GL_STENCIL_TEST);
        glClearStencil(0);
        glClear(GL_STENCIL_BUFFER_BIT);
        for (const auto& outline : insides.outlines) {
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glStencilFunc(GL_ALWAYS, 0, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
            for (const auto& contour : outline) draw(contour);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glStencilFunc(GL_NOTEQUAL, 0, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_ZERO);
            for (const auto& contour : outline) draw(contour);
        }
        glDisable(GL_STENCIL_TEST);
    }
    glBindVertexArray(0);
    glDisable(GL_BLEND);
}

void Renderer::upload_fills(const Scene& scene, const Bounds& bounds, const TraceConfig& cfg) {
    fills_.upload(scene, [&](const Shape& shape) -> std::optional<Vec3> {
        const Material& mat = resolve_material_id(shape_material_id(shape), scene.materials);
        const Vec3 fill = mat.color * mat.fill;
        if (!(fill.r > 0.0f || fill.g > 0.0f || fill.b > 0.0f)) return std::nullopt;
        return fill;
    });
    upload_bodies(scene, cfg.intensity);
    neon_.upload(scene, cfg.intensity);
    upload_places(scene, cfg.denoise);
    check_gl("Renderer: the GPU cannot hold the insides of the shapes");
    draw_fills(bounds);
}

void Renderer::upload_bodies(const Scene& scene, float intensity) {
    std::map<const Material*, Vec3> glows;
    bodies_.upload(scene, [&](const Shape& shape) -> std::optional<Vec3> {
        const Material& mat = resolve_material_id(shape_material_id(shape), scene.materials);
        if (!(mat.emission > 0.0f)) return std::nullopt;
        const auto [found, added] = glows.try_emplace(&mat);
        if (added) found->second = body_glow(mat) * intensity;
        return found->second;
    });
    body_intensity_ = intensity;
}

void Renderer::upload_places(const Scene& scene, bool wanted) {
    places_.drop();
    denoising_ = wanted;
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
}

bool Renderer::relight(const Scene& scene, const Bounds& bounds, const TraceConfig& cfg) {
    const float intensity = cfg.intensity;
    // A resize drops the targets. Neon shares the glowing bodies' texture,
    // so even removing its last lamp requires a fresh draw.
    const bool redraw = !inside_format_ || bounds != last_upload_bounds_ || !neon_.empty();
    const bool rescale = !bodies_.empty() && intensity != body_intensity_;
    uploaded_ = false;
    clear_gl_errors();
    const bool unchanged = upload_lights(scene, bounds, {width_, height_});
    if (!std::isfinite((float)(total_power_ * intensity)))
        throw std::invalid_argument("Renderer: the lights are too bright together");
    intensity_ = intensity;
    if (rescale) upload_bodies(scene, intensity);
    neon_.upload(scene, intensity);
    if (cfg.denoise != denoising_) upload_places(scene, cfg.denoise);
    denoised_at_.reset();
    check_gl("Renderer: the GPU cannot hold the insides of the shapes");
    if (redraw || rescale || !neon_.empty()) draw_fills(bounds);
    return unchanged;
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
    const GLuint light = resolve_light(LineSpace::Resolve::Preview).texture;
    // As far as floats reach. Beyond, what a ray brings is far over white or nothing, whatever the exposure.
    const float ray = std::log2(per_ray());
    exposure = std::clamp(exposure, std::max(-126.0f, -60.0f - ray), std::min(126.0f, 60.0f - ray));
    if (denoised_at_ == exposure) return;
    draw_bodies(last_upload_bounds_);
    denoised_at_.reset(); // what there is is written over
    const float a_ray = per_ray() * std::exp2(exposure);
    std::array<float, 9> to_light;
    for (int i = 0; i < 9; ++i) to_light[i] = wxyz_to_rgb_matrix()[i] * a_ray;
    denoised_ = denoiser_.run(light, places_texture_, to_light, a_ray, width_, height_);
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
    const auto draw = [&](const Insides& insides, const Target& target) {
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

// Three indirect dispatch words, counts of extra paths and split
// primaries, then one word per split primary. See BranchBuf in ears.glsl.
constexpr int64_t kExtrasOffset = 3 * sizeof(GLuint);
constexpr int64_t kQueueHeader = kExtrasOffset + 2 * sizeof(GLuint);

Renderer::TraceLimit Renderer::trace_limit(int depth, EarsPass pass) const {
    const int64_t block = limits_.block_bytes;
    const bool pilot = pass == EarsPass::Pilot;
    const bool split = pass == EarsPass::Split;
    const auto stride = int64_t(pilot ? sizeof(ears::Step) : segment_bytes(segment_format_));
    const int64_t capacity = std::min(block, kTraceBytes) / stride;
    // The first edge is shared by every child. Even an optimistic batch
    // must fit the queue, the indirect dispatch and the atomic counter.
    const int64_t paths = split ? ears::kChildren : 1;
    const int64_t edges = 1 + (int64_t(depth) - 1) * paths;
    const int64_t worst = pilot ? depth : edges * records_per_piece_;
    if (depth < 1 || worst > capacity)
        throw std::invalid_argument("Renderer: the path of one ray of that depth is more than is traced at once");
    const bool estimate = !pilot && records_per_ray_ && !reserve_full_paths_ && segment_format_ != SegmentFormat::Paths;
    const int64_t per_ray = estimate ? std::min(worst, records_per_ray_) : worst;
    // Give replay at least the same path budget as the primary dispatch.
    // Before it walks a single edge the GPU can check the actual queue.
    // On a miss, reserve for every possible child until the next fit.
    const int64_t visits = split && estimate && !policy_.reserve_all_children ? 2 : paths;
    int64_t rays = std::min({capacity / per_ray, limits_.groups_x * kGroupRays, kMaxTraceSteps / (depth * visits)});
    rays = std::min(rays, std::numeric_limits<uint32_t>::max() / worst);
    if (split) {
        // A queue entry holds batch-relative index * kChildren + extra count.
        rays = std::min<int64_t>(rays, std::numeric_limits<uint32_t>::max() / ears::kChildren);
        rays = std::min<int64_t>(rays, (block - kQueueHeader) / sizeof(GLuint));
    }
    return {rays, capacity, worst, per_ray};
}

int64_t Renderer::most_rays(int depth) const {
    return trace_limit(depth, ears_pass_).rays;
}

void Renderer::trace_and_draw(const TraceConfig& cfg, int64_t rays) {
    if (segment_format_ == SegmentFormat::Paths) throw std::logic_error("Renderer: the scene was uploaded for path inspection");
    if (!linespace_)
        throw std::runtime_error("Renderer: this GPU cannot hold an image of " + std::to_string(width_) + " x " +
                                 std::to_string(height_) + " in line space");
    const LineSpace::View view{last_upload_bounds_.min.x, last_upload_bounds_.min.y, viewport_scale_,
                               viewport_offset_x_, viewport_offset_y_};
    while (rays > 0) {
        if (linespace_->remaining() == 0) resolve_light(LineSpace::Resolve::Commit);
        const auto limit = trace_limit(cfg.depth, ears_pass_);
        const auto batch = std::min({linespace_->remaining(), rays, limit.rays});
        using Clock = std::chrono::steady_clock;
        Clock::time_point start;
        if (profiling_ != Profiling::Off) {
            glFinish();
            start = Clock::now();
        }
        const int64_t capacity = trace(cfg, batch, limit);
        GLuint extras = 0;
        if (profiling_ == Profiling::Counts && ears_pass_ == EarsPass::Split) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, branches_.id);
            glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, kExtrasOffset, sizeof extras, &extras);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
            check_gl("Renderer: could not read branch count");
        }
        if (profiling_ != Profiling::Off) {
            glFinish();
            trace_ms_ += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        }
        const int64_t count = linespace_->deposit(output_.id, traced_count_buffer_, capacity, segment_format_,
                                                  view, batch, extras);
        if (count > capacity) {
            if (count == std::numeric_limits<uint32_t>::max()) {
                policy_.reserve_all_children = true;
            } else if (count > limit.capacity) {
                reserve_full_paths_ = true;
            } else {
                const int64_t room = std::min(2 * count, limit.capacity);
                output_.reserve(room * segment_bytes(segment_format_));
            }
            continue;
        }
        preview_current_ = false;
        denoised_at_.reset();
        total_rays_ += batch;
        frame_records_ += count;
        records_per_ray_ = std::max<int64_t>(1, (frame_records_ + total_rays_ - 1) / total_rays_);
        intensity_ = cfg.intensity;
        rays -= batch;
        if (rays) finish();
    }
}

void Renderer::read_segments(Paths& out, int64_t capacity) {
    finish();
    uint32_t traced = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, traced_count_buffer_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(traced), &traced);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    check_gl("Renderer: could not read path count");
    if (traced > capacity) throw std::runtime_error("Renderer: truncated path buffer");
    const size_t before = out.rows.size();
    const size_t limit = out.max_bytes / sizeof(float);
    if (traced > (limit - before) / kSegmentFloats)
        throw std::length_error("trace_paths: path data exceeds max_bytes. Inspect fewer rays or raise max_bytes.");
    if (!traced) return;
    const size_t end = before + size_t(traced) * kSegmentFloats;
    if (end > out.rows.capacity())
        out.rows.reserve(std::max(end, std::min(limit, out.rows.capacity() * 2)));
    out.rows.resize(end);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, output_.id);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(traced * segment_bytes(segment_format_)),
                       out.rows.data() + before);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    check_gl("Renderer: could not read paths");
}

void Renderer::append_paths(const TraceConfig& cfg, int64_t rays, Paths& out) {
    if (segment_format_ != SegmentFormat::Paths) throw std::logic_error("Renderer: the scene was uploaded for drawing");
    clear();
    glProgramUniform1ui(trace_program_, glGetUniformLocation(trace_program_, "uPrimaryOffset"), out.primaries);
    check_gl("Renderer: could not set path numbering");
    // Keep staging small for a small requested result. A very deep path
    // still needs one complete row of the GPU buffer.
    const auto limit = trace_limit(cfg.depth, ears_pass_);
    const int64_t rows = std::max<size_t>(out.max_bytes, 4u << 20) / segment_bytes(SegmentFormat::Paths);
    const auto batch = std::min(limit.rays, std::max<int64_t>(1, rows / limit.worst));
    while (total_rays_ < rays) {
        const auto n = std::min(rays - total_rays_, batch);
        read_segments(out, trace(cfg, n, limit));
        total_rays_ += n;
    }
    out.primaries += uint32_t(rays);
}

void Renderer::TraceBuffer::release() {
    if (id) glDeleteBuffers(1, &id);
    id = 0;
    bytes = 0;
}

void Renderer::TraceBuffer::reserve(size_t size, GLenum usage) {
    if (size <= bytes) return;
    bytes = 0;
    if (!id) glGenBuffers(1, &id);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, id);
    glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(size), nullptr, usage);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    check_gl("Renderer: the GPU cannot hold the trace buffer");
    bytes = size;
}

int64_t Renderer::trace(const TraceConfig& cfg, int64_t rays, const TraceLimit& limit, const PilotBatch* observations) {
    if (!uploaded_) throw std::logic_error("Renderer: no scene has been uploaded");
    if (rays < 1 || rays > limit.rays) throw std::logic_error("Renderer: that many rays are not traced at once");
    if (!std::isfinite((float)(total_power_ * cfg.intensity)))
        throw std::invalid_argument("Renderer: the lights are too bright together");
    const int64_t worst = rays * limit.worst;
    // Use the estimate for storage as well as batch size. A larger buffer
    // left by a previous batch can absorb a miss without a second trace.
    const int64_t held = output_.bytes / segment_bytes(segment_format_);
    const int64_t max_segs = std::min({worst, limit.capacity, std::max(held, rays * limit.estimate)});
    clear_gl_errors();

    // Read the small pilot back separately from the draw-only buffer.
    const bool pilot = ears_pass_ == EarsPass::Pilot;
    if (pilot != (observations != nullptr)) throw std::logic_error("Renderer: wrong output for the trace pass");
    if (!pilot) output_.reserve(max_segs * segment_bytes(segment_format_));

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
    const Canvas canvas = trace_canvas_.value_or(Canvas{width_, height_});
    const auto vp = viewport_xform(view, canvas.width, canvas.height);
    constexpr float kBorderPx = 4.0f;
    float clip[] = {
        view.min.x + (-kBorderPx - vp.offset_x) / vp.scale,
        view.min.y + (-kBorderPx - vp.offset_y) / vp.scale,
        view.min.x + ((float)canvas.width + kBorderPx - vp.offset_x) / vp.scale,
        view.min.y + ((float)canvas.height + kBorderPx - vp.offset_y) / vp.scale,
    };
    const GLuint program = trace_program_;
    glUseProgram(program);
    const auto uniform = [program](const char* name) { return glGetUniformLocation(program, name); };
    if (pilot || policy_.table) {
        // Classify exactly the same way when inspecting the paths.
        glUniform4f(uniform("uEarsView"), 0.5f * (clip[0] + clip[2]), 0.5f * (clip[1] + clip[3]),
                    1.0f / (clip[2] - clip[0]), 1.0f / (clip[3] - clip[1]));
        if (pilot)
            glUniform1f(uniform("uPixels"), vp.scale);
        else
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, policy_.table);
    }
    if (ears_pass_ == EarsPass::Split) {
        const GLuint init[] = {0, 1, 1, 0, 0};
        branches_.reserve(kQueueHeader + sizeof(GLuint) * rays);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, branches_.id);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(init), init);
        glUniform1i(uniform("uReplay"), 0);
        glUniform1ui(uniform("uReplayBudget"), GLuint(kMaxTraceSteps / cfg.depth - rays));
    }
    if (segment_format_ == SegmentFormat::Paths) {
        const float reach = 100.0f * std::max({view.max.x - view.min.x, view.max.y - view.min.y, 1e-3f});
        clip[0] = view.min.x - reach;
        clip[1] = view.min.y - reach;
        clip[2] = view.max.x + reach;
        clip[3] = view.max.y + reach;
    }

    glUniform1ui(uniform("uNumCircles"), num_circles_);
    glUniform1ui(uniform("uNumSegmentRuns"), num_segment_runs_);
    glUniform1ui(uniform("uNumRuns"), num_runs_);
    glUniform1ui(uniform("uNumRegions"), num_regions_);
    glUniform1ui(uniform("uNumEllipses"), num_ellipses_);
    glUniform1ui(uniform("uNumLights"), num_lights_);
    glUniform1ui(uniform("uRayCount"), (GLuint)rays);
    // Ordering by the starting position as well as by heading narrows
    // one span by 16 and widens the other by 16. Do so when the sum of
    // the two distances across a workgroup decreases. See ray_of.
    const double extent = std::max(view.max.x - view.min.x, view.max.y - view.min.y);
    constexpr double tile = 16 * kGroupRays;
    constexpr double never = std::numeric_limits<GLuint>::max();
    const double block = width_per_radian_ > 0 ? tile * extent / width_per_radian_ : never;
    glUniform1ui(uniform("uPositionBlock"), GLuint(std::ceil(std::clamp(block, tile, never))));
    glUniform1ui(uniform("uRayBase"), pilot ? observations->base : GLuint(total_rays_));
    glUniform1ui(uniform("uSeed"), pilot ? observations->seed : trace_seed(cfg) ^ light_stream_);
    glUniform1ui(uniform("uMaxDepth"), cfg.depth);
    glUniform1ui(uniform("uMaxSegments"), (GLuint)max_segs);
    glUniform4fv(uniform("uClip"), 1, clip);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_1D, wavelength_lut_);
    glUniform1i(uniform("uSpectrumLUT"), 0);
    if (sampling_ == Sampling::Weighted) {
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_1D, wavelength_quantiles_);
        glUniform1i(uniform("uWavelengthQuantiles"), 1);
        glActiveTexture(GL_TEXTURE0);
    }

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, circle_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, segment_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, light_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, pilot ? observations->buffer : output_.id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, traced_count_buffer_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, light_shares_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, conic_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, ellipse_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, material_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, run_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, region_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, spectral_lines_ssbo_);

    glDispatchCompute((GLuint)((rays + kGroupRays - 1) / kGroupRays), 1, 1);
    if (ears_pass_ == EarsPass::Split) {
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
        glUniform1i(uniform("uReplay"), 1);
        glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, branches_.id);
        glDispatchComputeIndirect(0);
        glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    }
    check_gl("Renderer: the GPU did not trace"); // before the rays are counted

    // What was traced is read next, by the deposit or by read_segments, and the count is set back.
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    return max_segs;
}

void Renderer::finish() {
    glFinish();
    if ((GLEW_VERSION_4_5 || GLEW_KHR_robustness) && glGetGraphicsResetStatus() != GL_NO_ERROR)
        throw std::runtime_error("Renderer: the GPU reset the rendering context; the frame is lost");
}

const Renderer::Target& Renderer::resolve_light(LineSpace::Resolve mode) {
    if (!linespace_ || !linespace_->pending()) return light_;

    // A refresh must never change where we round to float. Until the
    // first full run the target can simply be overwritten. Later, keep
    // the committed runs intact and add the partial one on a copy.
    const bool add = total_rays_ > linespace_->pending();
    const bool preview = mode == LineSpace::Resolve::Preview;
    Target& target = add && preview ? preview_ : light_;
    if (preview && preview_current_) return target;
    if (add && preview) {
        if (!preview_.fbo && !preview_.create(width_, height_)) {
            preview_.drop();
            throw std::runtime_error("Renderer: the GPU cannot hold an intermediate preview");
        }
        glCopyImageSubData(light_.texture, GL_TEXTURE_2D, 0, 0, 0, 0, preview_.texture, GL_TEXTURE_2D, 0,
                           0, 0, 0, width_, height_, 1);
    }
    linespace_->resolve(target.fbo, add, mode);
    preview_current_ = preview;
    return target;
}

bool Renderer::settle(LineSpace::Resolve mode) {
    resolve_light(mode);
    if (!linespace_) return true;
    if (!linespace_->overflowed()) {
        if (mode == LineSpace::Resolve::Commit) linespace_->accept_counts();
        return true;
    }
    // With this much room a unit of light is one step of the slots' numbers at most: there is no more to gain.
    if (room_ > 1e4) throw std::runtime_error("Renderer: too much light in one place to add up");
    clear(4.0 * room_);
    return false;
}

// ─── The display stage ───────────────────────────────────────────────

void Renderer::update_display(const Look& look, float frame_height) {
    const Target& current = resolve_light(LineSpace::Resolve::Preview);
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
        glBindTexture(GL_TEXTURE_2D, clean ? denoised_ : current.texture);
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

void Renderer::read_pixels(std::vector<uint8_t>& out_rgb, const Look& look, float frame_height) {
    update_display(look, frame_height);
    // Flip the finished bytes. Changing the shader's sampling coordinates
    // instead can move a pixel by one code value, especially with glow.
    glBindFramebuffer(GL_FRAMEBUFFER, display_fbo_);
    if (!readback_) {
        glGenRenderbuffers(1, &readback_);
        glBindRenderbuffer(GL_RENDERBUFFER, readback_);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_RGB8, width_, height_);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_RENDERBUFFER, readback_);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            glDeleteRenderbuffers(1, &readback_);
            readback_ = 0;
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            throw std::runtime_error("Renderer: the GPU cannot hold the RGB readback buffer");
        }
    }
    glDrawBuffer(GL_COLOR_ATTACHMENT1);
    glBlitFramebuffer(0, 0, width_, height_, 0, height_, width_, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glFlush(); // let the GPU start while the CPU prepares the output

    out_rgb.resize(static_cast<size_t>(width_) * height_ * 3);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, display_fbo_);
    glReadBuffer(GL_COLOR_ATTACHMENT1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width_, height_, GL_RGB, GL_UNSIGNED_BYTE, out_rgb.data());
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    check_gl("Renderer: could not read the display pixels");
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
    if (exposure && !denoising_) throw std::invalid_argument("Renderer: this light was not traced to be denoised");
    if (exposure && per_ray() > 0.0f) {
        denoise(*exposure);
        out_rgb.resize((size_t)width_ * (size_t)height_ * 3);
        glBindTexture(GL_TEXTURE_2D, denoised_);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGB, GL_FLOAT, out_rgb.data());
        const float scale = std::exp2(-*denoised_at_);
        for (float& v : out_rgb) v *= scale;
        return;
    }
    const Target& current = resolve_light(LineSpace::Resolve::Preview);
    if (width_ <= 0 || height_ <= 0) {
        out_rgb.clear();
        return;
    }
    // Whole rows keep the conversion order unchanged. The accumulation
    // buffer and the output both start at the top of the image.
    constexpr size_t kScratchBytes = 8 * 1024 * 1024;
    const size_t stride = static_cast<size_t>(width_) * 3;
    const int block = std::clamp(static_cast<int>(kScratchBytes / (stride * sizeof(float))), 1, height_);
    std::vector<float> raw(stride * block);
    out_rgb.resize(stride * height_);
    glBindFramebuffer(GL_FRAMEBUFFER, current.fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    const float per_ray = this->per_ray();
    const float* m = wxyz_to_rgb_matrix();
    for (int first = 0; first < height_; first += block) {
        const int rows = std::min(block, height_ - first);
        glReadPixels(0, first, width_, rows, GL_RGB, GL_FLOAT, raw.data());
        for (int y = 0; y < rows; ++y) {
            const float* src = raw.data() + static_cast<size_t>(y) * stride;
            float* dst = out_rgb.data() + static_cast<size_t>(first + y) * stride;
            for (int x = 0; x < width_; ++x, src += 3, dst += 3)
                for (int c = 0; c < 3; ++c)
                    dst[c] = (m[3 * c] * src[0] + m[3 * c + 1] * src[1] + m[3 * c + 2] * src[2]) * per_ray;
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    check_gl("Renderer: could not read the accumulated light");
}

Measures Renderer::measure(const MeasureRequest& request) {
    if (!measurer_) measurer_ = std::make_unique<Measurer>();
    return measurer_->measure(display_texture_, width_, height_, request);
}
