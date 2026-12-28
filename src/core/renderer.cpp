#include "renderer.h"

#include "contacts.h"
#include "finish.h"
#include "glass.h"
#include "lamp.h"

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
#include <cstring>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <string>
#include <string_view>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <variant>

// Thin wrappers over gl_shader_utils.{h,cpp} so existing call sites
// inside renderer.cpp don't have to pass a label each time.

static GLuint compile_shader(GLenum type, const char* src) {
    return compile_gl_shader(type, src, "Shader");
}
static GLuint link_program(GLuint vert, GLuint frag) {
    return link_gl_program(vert, frag, "Shader");
}
static GLuint link_compute(GLuint cs) {
    return link_gl_compute(cs, "Compute shader");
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

// ─── GPU data structures (must match GLSL layout under std430) ───────

struct GPUCircle {
    float center[2];
    float radius;
    uint32_t material; // and the region, in the high 16 bits
};
static_assert(sizeof(GPUCircle) == 16);

struct GPUSegment {
    float a[2];
    float b[2];
    uint32_t material; // and the region, in the high 16 bits
    float _pad;
};
static_assert(sizeof(GPUSegment) == 24);

// An arc of a conic (see outline.h).
struct GPUConic {
    float p0[2];
    float p1[2];
    float p2[2];
    float w;
    uint32_t material; // and the region, in the high 16 bits
};
static_assert(sizeof(GPUConic) == 32);

// Consecutive pieces, all straight or all curved: some of a long outline and a circle around
// them, or those of short outlines, always tried (an endless radius).
struct GPURun {
    float center[2];
    float radius;
    uint32_t pieces; // how many in the low 8 bits, the first in those above
};
static_assert(sizeof(GPURun) == 16);
constexpr size_t kRunPieces = 8;
constexpr size_t kLongOutline = 32; // pieces; below, a circle costs more than it saves
constexpr size_t kMostPieces = 255; // what GPURun::pieces can count
constexpr float kEndless = 1e30f;

struct GPUEllipse {
    float center[2];
    float inv_a2, inv_b2;
    float rot_cos, rot_sin;
    uint32_t material; // and the region, in the high 16 bits
    float _pad;
};
static_assert(sizeof(GPUEllipse) == 32);

// A region a ray can be inside (trace.comp, "Media"): a word like those of its boundary
// primitives, with the material that fills it. The regions are followed by the layers of the
// contacts ("Contacts"): each the word its shape's primitive would carry if it were traced, and
// which sides of the traced one the shape's inside is on.
struct GPURegion {
    uint32_t medium;
    uint32_t layer;
};
static_assert(sizeof(GPURegion) == 8);
constexpr uint32_t kLastLayer = 1, kInsideOnNormalSide = 2, kInsideOnOtherSide = 4;

// A primitive's `material` word: the material's index, whether crossing the
// primitive changes the medium a ray is in, and the region it bounds.
constexpr uint32_t kMaterialMask = 0x7fffu, kBoundsMedium = 0x8000u;
constexpr uint32_t kMaxRegions = 1024; // trace.comp keeps one bit for each; from here on, a contact by its first layer

// How trace.comp numbers primitives: the kind in the top four bits, the index below.
enum PrimitiveKind : uint32_t { kCircle = 0, kSegment = 1, kConic = 2, kEllipse = 3 };

struct GPUMaterial {
    float cauchy_a, roughness, metallic, transmission; // the index is cauchy_a + cauchy_b / nm^2 ...
    float absorption, cauchy_b, albedo;
    uint32_t between; // not 0: no surface but one that goes from one to another along a piece, whose indices these are (low 16 bits, high 16)
    // The coefficients of its colour (color.h). Where `between` is not 0: which part of the way
    // between the two a piece is, from and to, and OutlinePiece::arm.
    float spectral_c0, spectral_c1, spectral_c2;
    float spectral; // 1 when anything about it depends on wavelength
    float sellmeier_b[3], sellmeier_c[3]; // ... or, with b[0] not 0, a Sellmeier formula (glass.h)

    auto operator<=>(const GPUMaterial&) const = default;
};
static_assert(sizeof(GPUMaterial) == 72);

struct GPULight {
    uint32_t type;    // 0=point, 1=segment, 2=projector, 3=the surface of a primitive, 4=the sky, 5=neon arc
    uint32_t around;  // projector: rays start around a circle of its radius, not along its aperture;
                      // type 3: the surface that shines, as the primitive's word would have it
    float level;      // what its spectrum is multiplied by: 1, but for a black body what brings its mean to 1
    float softness;
    float pos_a[2];       // type 3: how much of the piece's surface it is at the piece's two ends
    float pos_b[2];       // type 3: where the primitive is a contact, the shape's layer in it, else -1
    float dir[2];         // neon arc: control point between pos_a and pos_b, weight in source_radius,
                           // and the two slopes of the inverse arc length in spread and softness
    float spread;         // projector half-angle radians, 0 for point/segment
    float source_radius;  // projector aperture radius, 0 for point/segment
    float wavelength_min; // nm, default 380
    float wavelength_max; // nm, default 780
    uint32_t spectrum_type; // LightSpectrumType; black body: c0 is the temperature
    float spectral_c0;
    float spectral_c1;
    float spectral_c2;
    float whole[3];   // colour of the light's whole spectrum
    int32_t from;          // type 3: the primitive that shines, as trace.comp numbers them; else -1
    int32_t interior;      // type 3: +1 if the shape's inside is on the primitive's normal side, -1 if on the other, 0 if it has none
    float length;          // type 3: length of the primitive
    uint32_t lines_first;  // a spectrum of lines: its first line among all the lights' and how many it has
    uint32_t lines_count;
};
static_assert(sizeof(GPULight) == 104);

// One line of a light's spectrum: a bell about `nm`, `sigma` wide. `share_end` is where its
// share of the light ends among its spectrum's lines, the last at 1.
struct GPUSpectralLine {
    float nm, sigma, share_end, unused;
};

// An authored material as the tracer has it: one surface model whose numbers
// say which of reflection, refraction, scattering and absorption happen
// (GPUMaterial in trace.comp).
static GPUMaterial gpu_material(const Material& m) {
    const SpectralCoeffs c = rgb_to_spectral(m.color);
    const bool coloured = c.c1 != 0.0f || c.c2 != 0.0f;
    GPUMaterial g{};
    g.cauchy_a = 1.0f;
    g.spectral_c0 = c.c0;
    g.spectral_c1 = c.c1;
    g.spectral_c2 = c.c2;
    switch (m.kind) {
        case MaterialKind::Glass: {
            const Cauchy index = cauchy_of(m.ior, m.dispersion);
            g.cauchy_a = static_cast<float>(index.a);
            g.cauchy_b = static_cast<float>(index.b);
            if (const Glass* glass = find_glass(m.glass); glass && glass->sellmeier())
                for (int i = 0; i < 3; i++) {
                    g.sellmeier_b[i] = static_cast<float>(glass->b[i]);
                    g.sellmeier_c[i] = static_cast<float>(glass->c[i]);
                }
            g.absorption = m.absorption;
            g.roughness = m.roughness;
            g.transmission = 1.0f;
            g.albedo = 1.0f;
            g.spectral = m.dispersion != 0.0f || (coloured && m.absorption > 0.0f) ? 1.0f : 0.0f;
            break;
        }
        case MaterialKind::Mirror:
        case MaterialKind::Splitter:
            g.metallic = 1.0f;
            g.transmission = m.kind == MaterialKind::Splitter ? 1.0f : 0.0f;
            g.albedo = m.reflectance;
            g.roughness = m.roughness;
            g.spectral = coloured ? 1.0f : 0.0f;
            break;
        case MaterialKind::Diffuse:
            g.albedo = m.reflectance;
            g.spectral = coloured ? 1.0f : 0.0f;
            break;
        case MaterialKind::Absorber:
            break;
    }
    return g;
}

// Traced segment record: p0, p1, colour at p0, colour at p1 (see trace.comp).
static constexpr size_t kLineSegFloats = 12; // LineSeg in trace.comp
static constexpr size_t kLineSegBytes = kLineSegFloats * sizeof(float);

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

    if (!create_trace_shader(false))
        return false;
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
    linespace_.reset();
    glow_.release();
    delete_framebuffers();
    width_ = width;
    height_ = height;
    // Line space first: it is what a GPU refuses, and it says so before anything is allocated.
    auto linespace = std::make_unique<LineSpace>();
    if (!linespace->init(width, height, profiling_) || !create_framebuffers()) {
        delete_framebuffers();
        width_ = height_ = 0; // holds nothing: any size asked for next is a new one
        return false;
    }
    linespace_ = std::move(linespace);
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
    linespace_.reset();
    glow_.shutdown();
    neon_.shutdown();
    measurer_.reset();
    fills_.drop();
    bodies_.drop();
    delete_framebuffers();

    auto del_prog = [](GLuint& p) {
        if (p) { glDeleteProgram(p); p = 0; }
    };
    for (GLuint& program : trace_programs_) del_prog(program);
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
    del_buf(light_weights_ssbo_);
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

    return create_inside_buffers(GL_RGB16F);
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
    if (display_texture_) { glDeleteTextures(1, &display_texture_); display_texture_ = 0; }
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

bool Renderer::create_trace_shader(bool surfaces) {
    const std::string source = std::string("#version 430 core\n#define SURFACES ") + (surfaces ? "true" : "false") + "\n#line 1\n" + trace_comp;
    GLuint cs = compile_shader(GL_COMPUTE_SHADER, source.c_str());
    if (!cs) return false;
    GLuint& program = trace_programs_[surfaces];
    program = link_compute(cs);
    if (!program) return false;

    const auto sobol = sobol_directions();
    glUseProgram(program);
    glUniform1uiv(glGetUniformLocation(program, "uSobol"), 128, sobol.data());
    glUseProgram(0);
    return true;
}

bool Renderer::create_fill_shader() {
    GLuint v = compile_shader(GL_VERTEX_SHADER, fill_vert);
    GLuint f = compile_shader(GL_FRAGMENT_SHADER, fill_frag);
    if (!v || !f) return false;
    fill_program_ = link_program(v, f);
    if (!fill_program_) return false;
    fill_loc_bounds_min_ = glGetUniformLocation(fill_program_, "uBoundsMin");
    fill_loc_view_scale_ = glGetUniformLocation(fill_program_, "uViewScale");
    fill_loc_view_offset_ = glGetUniformLocation(fill_program_, "uViewOffset");
    fill_loc_resolution_ = glGetUniformLocation(fill_program_, "uResolution");
    return true;
}

bool Renderer::create_pp_shader() {
    GLuint v = compile_shader(GL_VERTEX_SHADER, postprocess_vert);
    GLuint f = compile_shader(GL_FRAGMENT_SHADER, (std::string(postprocess_frag) + aces2_glsl).c_str());
    if (!v || !f) return false;
    pp_program_ = link_program(v, f);
    if (!pp_program_) return false;
    const auto at = [&](const char* name) { return glGetUniformLocation(pp_program_, name); };
    pp_loc_ = {.light = at("uLight"), .to_light = at("uToLight"), .fill = at("uFill"),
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
    const float scale = viewport_scale_ > 0.0f ? viewport_scale_ : 1.0f;
    return total_rays_ > 0 ? scale / (float)total_rays_ : 0.0f;
}

void Renderer::clear() {
    if (linespace_)
        linespace_->discard();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    batch_counter_ = 0;
    total_rays_ = 0;
    last_trace_rays_ = 0;
}

// ─── Scene upload ────────────────────────────────────────────────────

void Renderer::upload_scene(const Scene& scene, const Bounds& bounds, std::optional<Canvas> frame) {
    std::vector<GPUCircle> circles;
    std::vector<GPUSegment> segs;
    std::vector<GPUConic> conics;
    std::vector<GPUEllipse> gpu_ellipses;

    // One GPU material per authored material in use; primitives refer to it
    // by index.
    std::vector<GPUMaterial> gpu_materials;
    std::map<std::string, uint32_t, std::less<>> material_index;
    auto add_material = [&](const GPUMaterial& m) {
        if (gpu_materials.size() > kMaterialMask)
            throw std::runtime_error("Renderer: a scene can hold at most 32768 materials");
        gpu_materials.push_back(m);
        return static_cast<uint32_t>(gpu_materials.size() - 1);
    };
    auto material_of = [&](std::string_view id) -> uint32_t {
        if (auto it = material_index.find(id); it != material_index.end())
            return it->second;
        const uint32_t index = add_material(gpu_material(resolve_material_id(id, scene.materials)));
        material_index.emplace(std::string(id), index);
        return index;
    };
    // A material as the surface of a body of another. Of a glass that is its roughness: what
    // depends on its index or its colour is the media's.
    std::map<std::string, uint32_t, std::less<>> surface_index;
    auto surface_of = [&](std::string_view id) -> uint32_t {
        const Material& m = resolve_material_id(id, scene.materials);
        if (m.kind != MaterialKind::Glass) return material_of(id);
        const auto [it, added] = surface_index.try_emplace(std::string(id), 0u);
        if (added) it->second = add_material(gpu_material(Material{.kind = MaterialKind::Glass, .ior = 1.0f, .roughness = m.roughness}));
        return it->second;
    };
    // The surface of a piece that starts with one and ends with another.
    std::map<std::tuple<uint32_t, uint32_t, float, float, float>, uint32_t> between_index;
    auto surface_between = [&](uint32_t from, uint32_t to, float part_from, float part_to, float arm) -> uint32_t {
        if (from == to) return from;
        const auto [it, added] = between_index.try_emplace({from, to, part_from, part_to, arm}, 0u);
        if (added) {
            GPUMaterial both{};
            both.between = from | to << 16;
            both.spectral_c0 = part_from;
            both.spectral_c1 = part_to;
            both.spectral_c2 = arm;
            it->second = add_material(both);
        }
        return it->second;
    };

    // What of the scene a ray can meet, with the material of its body. Glass on an open shape
    // bounds nothing: a session refuses it (scene_fault), and where it is drawn all the same,
    // while it is being edited, it is not there for a ray.
    struct Body {
        const Shape* shape;
        const Material* material;
        uint32_t material_index;
        bool closed;
        bool glows; // it or a surface of it: whether to look for what shines
        uint32_t bound = 0; // the part of its primitives' words that says which region they bound
        float area = std::numeric_limits<float>::infinity(); // of what it encloses
    };
    std::vector<Body> bodies;
    std::vector<Traced> traced; // each where its group puts it
    const auto add_body = [&](const Shape& shape, const Transform2D& placed) {
        const std::string& id = shape_material_id(shape);
        const Material& material = resolve_material_id(id, scene.materials);
        const bool closed = shape_is_closed(shape);
        if (material.kind == MaterialKind::Glass && !closed) return;
        bodies.push_back({&shape, &material, material_of(id), closed, uses_emissive_material(shape, scene.materials)});
        traced.push_back(trace_shape(shape, placed));
    };
    for (const Shape& shape : scene.shapes) add_body(shape, {});
    for (const Group& group : scene.groups)
        for (const Shape& shape : group.shapes) add_body(shape, group.transform);
    const std::vector<Contact> contacts = find_contacts(traced);

    // The regions that glass fills. A ray holds those it is inside as bits and is in the lowest
    // one set (trace.comp), so they are numbered from the innermost out: the smaller inside the
    // larger. Break ties by index, then by the actual optical coefficients (including Sellmeier).
    const auto medium_rank = [&](const Body& body) {
        return std::tie(body.material->ior, gpu_materials[body.material_index]);
    };
    std::vector<GPURegion> regions;
    {
        std::vector<uint32_t> order;
        for (uint32_t i = 0; i < bodies.size(); ++i) {
            if (!bodies[i].closed) continue;
            bodies[i].area = std::visit(overloaded{
                [](const Circle& c) { return PI * c.radius * c.radius; },
                [](const Ellipse& e) { return PI * e.semi_a * e.semi_b; },
                [](const Outline& outline) { return contours_area(outline.flatten(64)); },
            }, traced[i]);
            if (bodies[i].material->kind == MaterialKind::Glass) order.push_back(i);
        }
        if (order.size() > kMaxRegions)
            throw std::runtime_error("Renderer: a scene can hold at most 1024 separate bodies of glass");
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            return bodies[a].area != bodies[b].area ? bodies[a].area < bodies[b].area : medium_rank(bodies[a]) > medium_rank(bodies[b]);
        });
        for (const uint32_t i : order) {
            bodies[i].bound = kBoundsMedium | static_cast<uint32_t>(regions.size()) << 16;
            regions.push_back({bodies[i].material_index | bodies[i].bound, 0u});
        }
    }
    num_regions_ = (int)regions.size();

    // The tracer that knows of them is for a scene that has a contact, or a body with a surface
    // that is not its own.
    surfaces_ = !contacts.empty();

    // The surface a body has where a piece of its outline names `edge`: that, its own, or its material.
    static const std::string unnamed;
    const auto surface_id = [&](const Body& body, const std::string& edge) -> const std::string& {
        return effective_surface_id(*body.shape, *body.material, edge);
    };
    const auto surface_index_of = [&](const Body& body, const std::string& id) {
        if (id == shape_material_id(*body.shape)) return body.material_index;
        surfaces_ = true;
        return surface_of(id);
    };

    // Primitives whose surface shines. One that goes from one surface to another shines as each
    // of them, by the share there is of it: `at_start` and `at_end` are 1 and 0, or 0 and 1.
    struct Emitter {
        uint32_t prim;
        float length;
        float intensity;
        int32_t interior;
        const Material* material; // whose emission it is
        uint32_t surface;
        int32_t layer;
        float at_start, at_end;
    };
    std::vector<Emitter> emitters;

    // A piece of a body as part of a primitive that runs the same way or the other: the surface it
    // gives it, and what of that shines from it. `piece` is null for a circle or an ellipse.
    const auto surface_word = [&](const Body& body, const OutlinePiece* piece, bool reversed) -> uint32_t {
        const uint32_t from = surface_index_of(body, surface_id(body, piece ? piece->surface_from : unnamed));
        if (!piece || piece->surface_from == piece->surface_to) return from | body.bound;
        const uint32_t to = surface_index_of(body, surface_id(body, piece->surface_to));
        return body.bound | (reversed ? surface_between(to, from, 1.0f - piece->part_to, 1.0f - piece->part_from, 1.0f - piece->arm)
                                      : surface_between(from, to, piece->part_from, piece->part_to, piece->arm));
    };
    const auto shines = [&](uint32_t prim, const Body& body, const OutlinePiece* piece, bool reversed, uint32_t word, float length, int32_t layer) {
        if (!(length > 0.0f)) return;
        // Outlines have their inside on the left, which is the side of a piece's normal; those of circles and ellipses point out.
        const int32_t interior = !body.closed ? 0 : piece && !reversed ? 1 : -1;
        const auto shine = [&](const std::string& id, float at_start, float at_end) {
            const Material& m = resolve_material_id(id, scene.materials);
            if (m.emission > 0.0f)
                emitters.push_back({prim, length, m.emission * length, interior, &m, word & kMaterialMask, layer, at_start, at_end});
        };
        const std::string& from = surface_id(body, piece ? piece->surface_from : unnamed);
        const std::string& to = surface_id(body, piece ? piece->surface_to : unnamed);
        if (from == to) return shine(from, 1.0f, 1.0f);
        shine(reversed ? to : from, 1.0f, 0.0f);
        shine(reversed ? from : to, 0.0f, 1.0f);
    };

    // Where the pieces of each outline start among all of a kind, for cutting them into runs.
    std::vector<size_t> outline_segs, outline_conics;

    // The contact a piece is part of. The first shape's piece is traced for all of them.
    std::map<std::pair<uint32_t, uint32_t>, const Contact*> contact_of;
    for (const Contact& contact : contacts)
        for (const TouchingPiece& part : contact) contact_of[{part.shape, part.piece}] = &contact;

    // Trace a piece, or a circle or an ellipse: `add` is given its word and returns its number.
    const auto trace_piece = [&](uint32_t shape, uint32_t piece, const OutlinePiece* own, float around, auto&& add) {
        const Body& body = bodies[shape];
        const auto length = [&] { return own ? own->length() : around; };
        const auto found = contact_of.empty() ? contact_of.end() : contact_of.find({shape, piece});
        if (found == contact_of.end()) {
            const uint32_t word = surface_word(body, own, false), prim = add(word);
            if (body.glows) shines(prim, body, own, false, word, length(), -1);
            return;
        }
        const Contact& contact = *found->second;
        if (contact.front().shape != shape || contact.front().piece != piece) return;
        // Its layers, from the smallest body out and open shapes last: that is the order in which
        // they are looked at, and it must not be that of the scene.
        struct Layer {
            const Body* body;
            const OutlinePiece* piece;
            bool reversed;
            uint32_t word;
        };
        std::vector<Layer> layers;
        for (const TouchingPiece& part : contact) {
            const Outline* outline = std::get_if<Outline>(&traced[part.shape]);
            const OutlinePiece* its = outline ? &outline->pieces[part.piece] : nullptr;
            layers.push_back({&bodies[part.shape], its, part.reversed, surface_word(bodies[part.shape], its, part.reversed)});
        }
        // shown_surface keeps the first of otherwise equal layers. Prefer the brighter
        // coating. Compare both ends in the layer's own direction, independent of which
        // primitive represents the contact, including the part of a blended corner.
        const auto rank = [&](const Layer& l) {
            const auto coat = [&](const std::string& edge) {
                const Material& m = resolve_material_id(surface_id(*l.body, edge), scene.materials);
                return std::tie(m.emission, m.kind, m.reflectance, m.roughness, m.color, m.emission_spectrum);
            };
            const auto* p = l.piece;
            return std::tuple(coat(p ? p->surface_from : unnamed), coat(p ? p->surface_to : unnamed),
                              p ? p->part_from : 0.0f, p ? p->part_to : 1.0f, p ? p->arm : 0.5f,
                              p && std::tie(p->p0.x, p->p0.y) < std::tie(p->p2.x, p->p2.y), medium_rank(*l.body));
        };
        std::sort(layers.begin(), layers.end(), [&](const Layer& a, const Layer& b) {
            return a.body->area != b.body->area ? a.body->area < b.body->area : rank(a) > rank(b);
        });
        const size_t first = regions.size() - num_regions_;
        if (kMaxRegions + first + layers.size() > 0xffffu)
            throw std::runtime_error("Renderer: too many bodies of the scene touch one another");
        const uint32_t prim = add(kBoundsMedium | static_cast<uint32_t>(kMaxRegions + first) << 16);
        for (const Layer& l : layers) {
            const bool inside_left = l.piece && !l.reversed;
            regions.push_back({l.word, (&l == &layers.back() ? kLastLayer : 0u) |
                                           (!l.body->closed ? 0u : inside_left ? kInsideOnNormalSide : kInsideOnOtherSide)});
            if (l.body->glows) shines(prim, *l.body, l.piece, l.reversed, l.word, length(), static_cast<int32_t>(&l - layers.data()));
        }
    };
    for (uint32_t s = 0; s < bodies.size(); ++s) {
        std::visit(overloaded{
            [&](const Circle& c) {
                if (!(c.radius > 0.0f))
                    return;
                trace_piece(s, 0, nullptr, TWO_PI * c.radius, [&](uint32_t word) {
                    circles.push_back({{c.center.x, c.center.y}, c.radius, word});
                    return kCircle << 28 | (uint32_t)(circles.size() - 1);
                });
            },
            [&](const Ellipse& e) {
                if (!(e.semi_a > 0.0f) || !(e.semi_b > 0.0f))
                    return;
                const float cr = std::cos(e.rotation), sr = std::sin(e.rotation);
                trace_piece(s, 0, nullptr, shape_perimeter(e), [&](uint32_t word) {
                    gpu_ellipses.push_back({{e.center.x, e.center.y}, 1.0f / (e.semi_a * e.semi_a),
                                            1.0f / (e.semi_b * e.semi_b), cr, sr, word, 0.0f});
                    return kEllipse << 28 | (uint32_t)(gpu_ellipses.size() - 1);
                });
            },
            [&](const Outline& outline) {
                outline_segs.push_back(segs.size());
                outline_conics.push_back(conics.size());
                for (uint32_t i = 0; i < outline.pieces.size(); ++i) {
                    const OutlinePiece& p = outline.pieces[i];
                    trace_piece(s, i, &p, 0.0f, [&](uint32_t word) {
                        if (p.straight()) {
                            segs.push_back({{p.p0.x, p.p0.y}, {p.p2.x, p.p2.y}, word, 0.0f});
                            return kSegment << 28 | (uint32_t)(segs.size() - 1);
                        }
                        conics.push_back({{p.p0.x, p.p0.y}, {p.p1.x, p.p1.y}, {p.p2.x, p.p2.y}, p.w, word});
                        return kConic << 28 | (uint32_t)(conics.size() - 1);
                    });
                }
            },
        }, traced[s]);
    }

    std::vector<GPULight> gpu_lights;
    std::vector<float> cum_weights;
    std::vector<GPUSpectralLine> spectral_lines;
    float total = 0.0f;

    last_upload_bounds_ = bounds;

    // The numbers of a light that are its spectrum's.
    const auto set_spectrum = [&](GPULight& gl, const LightSpectrum& spectrum) {
        gl.wavelength_min = spectrum.type == LightSpectrumType::Range ? spectrum.wavelength_min : 380.0f;
        gl.wavelength_max = spectrum.type == LightSpectrumType::Range ? spectrum.wavelength_max : 780.0f;
        gl.spectrum_type = static_cast<uint32_t>(spectrum.type);
        const SpectralCoeffs coeffs = rgb_to_spectral(spectrum.color);
        const double kelvin = spectrum.temperature;
        if (spectrum.type == LightSpectrumType::Color) {
            gl.spectral_c0 = coeffs.c0;
            gl.spectral_c1 = coeffs.c1;
            gl.spectral_c2 = coeffs.c2;
        } else if (spectrum.type == LightSpectrumType::Blackbody) {
            gl.spectral_c0 = (float)kelvin;
        } else if (spectrum.type == LightSpectrumType::Lines) {
            gl.lines_first = (uint32_t)spectral_lines.size();
            gl.lines_count = (uint32_t)spectrum.lines.size();
            double share_end = 0.0;
            for (size_t i = 0; i < spectrum.lines.size(); ++i) {
                share_end += line_share(spectrum, i);
                spectral_lines.push_back({spectrum.lines[i].wavelength, (float)line_sigma(spectrum.lines[i]),
                                          i + 1 == spectrum.lines.size() ? 1.0f : (float)share_end, 0.0f});
            }
        }

        const LightColour colour = light_colour(spectrum);
        gl.level = colour.level;
        gl.whole[0] = colour.whole.r; gl.whole[1] = colour.whole.g; gl.whole[2] = colour.whole.b;
    };
    // Every light has its share of the rays. One that is off has none and is left out: the tracer
    // chooses among lights that shine.
    const auto add_light = [&](const GPULight& gl, float intensity) {
        total += intensity;
        cum_weights.push_back(total);
        gpu_lights.push_back(gl);
    };

    const auto lamp = [&](const Light& source, const Transform2D& placed) {
        const float intensity = std::visit([](const auto& l) { return l.intensity; }, source);
        if (!(intensity > 0.0f)) return;
        GPULight gl{};
        gl.from = -1;
        std::visit([&](const auto& l) { set_spectrum(gl, l.spectrum); }, source);
        // A neon keeps its original vertices. Stretch the conics they
        // describe, as for a grouped Path.
        const bool neon = std::holds_alternative<NeonLight>(source);
        const Light light = neon ? source : transform_light(source, placed);
        std::visit(overloaded{
            [&](const PointLight& l) {
                gl.type = 0;
                gl.pos_a[0] = l.position.x; gl.pos_a[1] = l.position.y;
            },
            [&](const SegmentLight& l) {
                gl.type = 1;
                gl.pos_a[0] = l.a.x; gl.pos_a[1] = l.a.y;
                gl.pos_b[0] = l.b.x; gl.pos_b[1] = l.b.y;
            },
            [&](const NeonLight& l) {
                const Traced line = trace_shape(l.path(), placed);
                for (const NeonPiece& p : neon_emitters(std::get<Outline>(line))) {
                    gl.type = p.w == 0 ? 1 : 5;
                    gl.pos_a[0] = p.a.x; gl.pos_a[1] = p.a.y;
                    gl.pos_b[0] = p.b.x; gl.pos_b[1] = p.b.y;
                    gl.dir[0] = p.control.x; gl.dir[1] = p.control.y;
                    gl.source_radius = p.w;
                    gl.spread = p.first;
                    gl.softness = p.last;
                    add_light(gl, intensity * p.length);
                }
            },
            [&](const ProjectorLight& l) {
                gl.type = 2;
                gl.softness = l.softness;
                gl.pos_a[0] = l.position.x; gl.pos_a[1] = l.position.y;
                gl.around = l.source == ProjectorSource::Ball ? 1u : 0u;
                Vec2 d = l.direction.normalized();
                gl.dir[0] = d.x; gl.dir[1] = d.y;
                gl.spread = l.spread * 0.5f; // store half-angle
                gl.source_radius = l.source_radius;
            },
        }, light);
        if (!neon) add_light(gl, intensity);
    };
    for (const Light& light : scene.lights) lamp(light, {});
    for (const Group& group : scene.groups)
        for (const Light& light : group.lights) lamp(light, group.transform);
    if (scene.sky.intensity > 0.0f) {
        // The sky comes in through a circle around everything, evenly along it and by Lambert's
        // law, which is what light the same from every side does. The circle holds the shapes,
        // since any of them changes the light that reaches a point, and what the frame shows.
        // The light inside is the power that comes in over twice the radius.
        // The image shows more than `bounds` where its shape is not theirs.
        const Canvas canvas = frame.value_or(Canvas{width_, height_});
        const ViewportXform view = viewport_xform(bounds, canvas.width, canvas.height);
        const Vec2 shown_min = bounds.min - Vec2{view.offset_x, view.offset_y} / view.scale;
        Bounds all{shown_min, shown_min + Vec2{(float)canvas.width, (float)canvas.height} / view.scale};
        const Bounds held = compute_bounds(scene, 0.0f);
        all.min = {std::min(held.min.x, all.min.x), std::min(held.min.y, all.min.y)};
        all.max = {std::max(held.max.x, all.max.x), std::max(held.max.y, all.max.y)};
        const Vec2 centre = (all.min + all.max) * 0.5f;
        const float radius = (all.max - centre).length() * 1.001f;
        GPULight gl{};
        gl.type = 4;
        gl.from = -1;
        gl.pos_a[0] = centre.x; gl.pos_a[1] = centre.y;
        gl.source_radius = radius;
        set_spectrum(gl, scene.sky.spectrum);
        add_light(gl, scene.sky.intensity * 2.0f * radius);
    }
    std::map<const Material*, GPULight> glows; // a spectrum takes far longer to work out than a piece to add
    for (const Emitter& e : emitters) {
        const auto [found, added] = glows.try_emplace(e.material);
        if (added) set_spectrum(found->second, e.material->emission_spectrum);
        GPULight gl = found->second;
        gl.type = 3;
        gl.from = (int32_t)e.prim;
        gl.interior = e.interior;
        gl.length = e.length;
        gl.around = e.surface;
        gl.pos_a[0] = e.at_start; gl.pos_a[1] = e.at_end;
        gl.pos_b[0] = (float)e.layer;
        add_light(gl, e.intensity);
    }

    // The runs of pieces a ray is tried against before the pieces themselves. A conic arc lies
    // within the triangle of its three points, its weight being positive.
    std::vector<GPURun> runs;
    const auto cut_runs = [&](std::vector<size_t> starts, size_t count, auto&& points_of) {
        const auto add = [&](Vec2 centre, float radius, size_t first, size_t end) {
            runs.push_back({{centre.x, centre.y}, radius, (uint32_t)(first << 8 | (end - first))});
        };
        size_t tried = 0; // the first piece in no run yet
        const auto add_short = [&](size_t end) {
            for (; tried < end; tried = std::min(tried + kMostPieces, end))
                add({}, kEndless, tried, std::min(tried + kMostPieces, end));
        };
        starts.push_back(count);
        for (size_t o = 0; o + 1 < starts.size(); ++o) {
            if (starts[o + 1] - starts[o] < kLongOutline) continue;
            add_short(starts[o]);
            for (; tried < starts[o + 1]; tried = std::min(tried + kRunPieces, starts[o + 1])) {
                const size_t end = std::min(tried + kRunPieces, starts[o + 1]);
                std::vector<Vec2> points;
                for (size_t i = tried; i < end; ++i) points_of(i, points);
                Vec2 lo = points[0], hi = points[0];
                for (const Vec2 p : points) {
                    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)};
                    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)};
                }
                const Vec2 centre = (lo + hi) * 0.5f;
                float radius = 0.0f;
                for (const Vec2 p : points) radius = std::max(radius, (p - centre).length());
                add(centre, radius, tried, end);
            }
        }
        add_short(count);
    };
    cut_runs(outline_segs, segs.size(), [&](size_t i, std::vector<Vec2>& points) {
        points.insert(points.end(), {{segs[i].a[0], segs[i].a[1]}, {segs[i].b[0], segs[i].b[1]}});
    });
    num_segment_runs_ = (int)runs.size();
    cut_runs(outline_conics, conics.size(), [&](size_t i, std::vector<Vec2>& points) {
        const GPUConic& k = conics[i];
        points.insert(points.end(), {{k.p0[0], k.p0[1]}, {k.p1[0], k.p1[1]}, {k.p2[0], k.p2[1]}});
    });
    num_runs_ = (int)runs.size();

    num_circles_ = (int)circles.size();
    num_ellipses_ = (int)gpu_ellipses.size();
    num_lights_ = (int)gpu_lights.size();
    records_per_piece_ = 1;
    for (const GPUMaterial& m : gpu_materials)
        if (m.absorption > 0.0f && (m.spectral_c1 != 0.0f || m.spectral_c2 != 0.0f))
            records_per_piece_ = 4;
    total_light_intensity_ = total;

    if (surfaces_ && !trace_programs_[1] && !create_trace_shader(true))
        throw std::runtime_error("Renderer: the tracer of scenes with surfaces and contacts does not compile");

    // Upload SSBOs
    auto upload = [](GLuint& ssbo, const void* data, size_t bytes) {
        if (!ssbo) glGenBuffers(1, &ssbo);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
        glBufferData(GL_SHADER_STORAGE_BUFFER, std::max(bytes, (size_t)4), data, GL_STATIC_DRAW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    };

    upload(circle_ssbo_, circles.data(), circles.size() * sizeof(GPUCircle));
    upload(segment_ssbo_, segs.data(), segs.size() * sizeof(GPUSegment));
    upload(conic_ssbo_, conics.data(), conics.size() * sizeof(GPUConic));
    upload(run_ssbo_, runs.data(), runs.size() * sizeof(GPURun));
    upload(ellipse_ssbo_, gpu_ellipses.data(), gpu_ellipses.size() * sizeof(GPUEllipse));
    upload(light_ssbo_, gpu_lights.data(), gpu_lights.size() * sizeof(GPULight));
    upload(light_weights_ssbo_, cum_weights.data(), cum_weights.size() * sizeof(float));
    upload(spectral_lines_ssbo_, spectral_lines.data(), spectral_lines.size() * sizeof(GPUSpectralLine));
    upload(material_ssbo_, gpu_materials.data(), gpu_materials.size() * sizeof(GPUMaterial));
    upload(region_ssbo_, regions.data(), regions.size() * sizeof(GPURegion));

    update_viewport(bounds);
}

// ─── Viewport update ────────────────────────────────────────────────

void Renderer::update_viewport(const Bounds& bounds) {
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
    // more than once and some outside it; `draw` counts, sample by sample, the
    // turns the outline makes about each, and draws where there is one. No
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

    // An outline: its fan first adds to the stencil where a triangle turns one way and takes
    // from it where it turns the other, and leaves there the turns the outline makes about each
    // sample, a whole number and so exact. The fan drawn again then colours the samples where
    // that is not 0, and puts each back to 0 as it does: once, however many triangles cover it.
    if (!insides.outlines.empty()) {
        glEnable(GL_STENCIL_TEST);
        glClearStencil(0);
        glClear(GL_STENCIL_BUFFER_BIT);
        for (const auto& [first, count] : insides.outlines) {
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glStencilFunc(GL_ALWAYS, 0, 0xFF);
            glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_KEEP, GL_INCR_WRAP);
            glStencilOpSeparate(GL_BACK, GL_KEEP, GL_KEEP, GL_DECR_WRAP);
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

void Renderer::upload_fills(const Scene& scene, const Bounds& bounds, float intensity) {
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
    redraw_fills(bounds);
}

void Renderer::redraw_fills(const Bounds& bounds) {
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
    draw(fills_, fill_target_);
    if (!bodies_.empty()) draw(bodies_, bodies_target_); // read only when there are any
    if (!neon_.empty()) {
        glBindFramebuffer(GL_FRAMEBUFFER, bodies_target_.fbo);
        if (bodies_.empty()) glClear(GL_COLOR_BUFFER_BIT);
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

void Renderer::trace_and_draw(const TraceConfig& cfg) {
    trace_and_draw_multi(cfg, 1);
}

void Renderer::trace_and_draw_multi(const TraceConfig& cfg, int num_dispatches) {
    trace(cfg, num_dispatches);
    draw_trace_output(output_ssbo_, traced_count_buffer_, last_trace_capacity_, last_trace_rays_, cfg.intensity);
}

void Renderer::read_segments(std::vector<float>& out) {
    out.clear();
    if (!output_ssbo_ || !traced_count_buffer_ || last_trace_rays_ <= 0)
        return;
    finish();
    uint32_t traced = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, traced_count_buffer_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(traced), &traced);
    const size_t count = std::min<size_t>(traced, last_trace_capacity_);
    out.resize(count * kLineSegFloats);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, output_ssbo_);
    if (count > 0)
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, (GLsizeiptr)(count * kLineSegBytes), out.data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    const float power = last_trace_intensity_ * total_light_intensity_;
    const float scale = power > 0.0f ? 1.0f / power : 0.0f;
    for (size_t i = 0; i < count; ++i) {
        float* v = &out[i * kLineSegFloats];
        for (int k = 4; k < 10; ++k)
            v[k] *= scale;
    }
}

void Renderer::trace(const TraceConfig& cfg, int num_dispatches) {
    const size_t rays = (size_t)cfg.batch_size * (size_t)num_dispatches;
    const size_t max_segs = rays * (size_t)cfg.depth * (size_t)records_per_piece_;

    // Reallocate output SSBO if needed
    if (max_segs > max_output_segments_) {
        max_output_segments_ = max_segs;
        if (!output_ssbo_) glGenBuffers(1, &output_ssbo_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, output_ssbo_);
        while (glGetError() != GL_NO_ERROR) {
        } // so that the check below sees only this allocation
        glBufferData(GL_SHADER_STORAGE_BUFFER, max_segs * kLineSegBytes, nullptr, GL_DYNAMIC_COPY);
        GLenum err = glGetError();
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        if (err == GL_OUT_OF_MEMORY)
            throw std::runtime_error("Renderer: trace output buffer allocation exceeded available GPU memory");
        if (err != GL_NO_ERROR)
            throw std::runtime_error("Renderer: trace output buffer allocation failed");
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
    const float scale = viewport_scale_ > 0.0f ? viewport_scale_ : 1.0f;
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

    const GLuint program = trace_programs_[surfaces_];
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
    glUniform1f(uniform("uIntensity"), cfg.intensity);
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
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, light_weights_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, conic_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, ellipse_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, material_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, run_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, region_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, spectral_lines_ssbo_);

    glDispatchCompute((GLuint)((rays + 63u) / 64u), 1, 1);
    batch_counter_ += (uint32_t)num_dispatches;
    last_trace_rays_ = (int64_t)rays;
    total_rays_ += last_trace_rays_;

    // What was traced is read next, by the deposit or by read_segments, and the count is set back.
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);

    last_trace_intensity_ = cfg.intensity;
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

void Renderer::draw_trace_output(GLuint output_ssbo, GLuint traced_count, size_t capacity, int64_t rays,
                                 float intensity) {
    if (output_ssbo == 0 || traced_count == 0)
        return;

    if (!linespace_)
        throw std::runtime_error("Renderer: this GPU cannot hold an image of " + std::to_string(width_) + " x " +
                                 std::to_string(height_) + " in line space");
    if (linespace_->must_resolve_before(rays, intensity))
        linespace_->resolve(fbo_);
    const LineSpace::View view{last_upload_bounds_.min.x, last_upload_bounds_.min.y, viewport_scale_,
                               viewport_offset_x_, viewport_offset_y_};
    linespace_->deposit(output_ssbo, traced_count, capacity, view, intensity, rays);
}

// ─── The display stage ───────────────────────────────────────────────

void Renderer::update_display(const Look& look, float frame_height) {
    flush_linespace();
    glUseProgram(pp_program_);
    // What has accumulated in a pixel grows with the rays traced and falls with the pixels per
    // world unit (a smaller pixel catches less of a ray). per_ray() takes both out.
    float to_light[9];
    for (int i = 0; i < 9; ++i) to_light[i] = wxyz_to_rgb_matrix()[i] * per_ray();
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
        glBindTexture(GL_TEXTURE_2D, float_texture_);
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
static void flip_rgb8_rows(uint8_t* data, int width, int height,
                           std::vector<uint8_t>& row_scratch) {
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 3u;
    row_scratch.resize(row_bytes);
    for (int y = 0; y < height / 2; ++y) {
        uint8_t* top = data + static_cast<std::size_t>(y) * row_bytes;
        uint8_t* bot = data + static_cast<std::size_t>(height - 1 - y) * row_bytes;
        std::memcpy(row_scratch.data(), top, row_bytes);
        std::memcpy(top, bot, row_bytes);
        std::memcpy(bot, row_scratch.data(), row_bytes);
    }
}

void Renderer::read_pixels(std::vector<uint8_t>& out_rgb, const Look& look, float frame_height) {
    update_display(look, frame_height);
    out_rgb.resize(width_ * height_ * 3);
    glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, display_fbo_);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width_, height_, GL_RGB, GL_UNSIGNED_BYTE, out_rgb.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    flip_rgb8_rows(out_rgb.data(), width_, height_, rgb_row_buffer_);
}

void Renderer::read_light(std::vector<float>& out_rgb) {
    flush_linespace();
    const size_t pixels = (size_t)width_ * (size_t)height_;
    std::vector<float> raw(pixels * 3);
    glFinish();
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
