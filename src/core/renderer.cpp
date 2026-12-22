#include "renderer.h"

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
#include <string>
#include <string_view>
#include <utility>
#include <stdexcept>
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

// Direction numbers of Sobol dimensions 2 to 4 (Joe & Kuo), 32 each; the
// first dimension is bit reversal and needs none.
static std::array<uint32_t, 96> sobol_directions() {
    struct Dim {
        int degree;
        uint32_t coeffs;
        uint32_t m[3];
    };
    constexpr Dim dims[3] = {{1, 0, {1, 0, 0}}, {2, 1, {1, 3, 0}}, {3, 1, {1, 3, 1}}};
    std::array<uint32_t, 96> out{};
    for (int d = 0; d < 3; ++d) {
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

// ─── Viewport helpers ────────────────────────────────────────────────
//
// ViewportXform and viewport_xform() live in image_analysis.h so the same
// aspect-fit math is shared between the GL upload path and the CPU-side
// frame analyser. The historical `compute_viewport_xform` helper used to
// live here as a static — keep a thin alias for the call sites below.

namespace {
inline ViewportXform compute_viewport_xform(const Bounds& bounds, int width, int height) {
    return viewport_xform(bounds, width, height);
}
}  // namespace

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

struct GPUEllipse {
    float center[2];
    float inv_a2, inv_b2;
    float rot_cos, rot_sin;
    uint32_t material; // and the region, in the high 16 bits
    float _pad;
};
static_assert(sizeof(GPUEllipse) == 32);

// A region a ray can be inside (trace.comp): what its boundary primitives carry, and its size.
struct GPURegion {
    uint32_t medium;
    float area;
};
static_assert(sizeof(GPURegion) == 8);

// A primitive's `material` word: the material's index, whether crossing the
// primitive changes the medium a ray is in, and the region it bounds.
constexpr uint32_t kMaterialMask = 0x7fffu, kBoundsMedium = 0x8000u;
constexpr uint32_t kMaxRegions = 1024; // trace.comp keeps one bit for each

// How trace.comp numbers primitives: the kind in the top four bits, the index below.
enum PrimitiveKind : uint32_t { kCircle = 0, kSegment = 1, kConic = 2, kEllipse = 3 };

struct GPUMaterial {
    float ior, roughness, metallic, transmission;
    float absorption, cauchy_b, albedo;
    float medium; // 1 when crossing its boundary changes the medium a ray is in
    float spectral_c0, spectral_c1, spectral_c2;
    float spectral; // 1 when anything about it depends on wavelength
};
static_assert(sizeof(GPUMaterial) == 48);

struct GPULight {
    uint32_t type;    // 0=point, 1=segment, 2=projector, 3=the surface of a primitive
    uint32_t profile; // ProjectorProfile for type=2, ignored otherwise
    float intensity;
    float softness;
    float pos_a[2];
    float pos_b[2];
    float dir[2];
    float spread;         // projector half-angle radians, 0 for point/segment
    float source_radius;  // projector aperture radius, 0 for point/segment
    float wavelength_min; // nm, default 380
    float wavelength_max; // nm, default 780
    uint32_t spectrum_type; // LightSpectrumType: 0=range, 1=color
    float spectral_c0;
    float spectral_c1;
    float spectral_c2;
    float whole[3];   // colour of the light's whole spectrum
    int32_t from;          // type 3: the primitive that shines, as trace.comp numbers them; else -1
    int32_t interior;      // type 3: +1 if the shape's inside is on the primitive's normal side, -1 if on the other, 0 if it has none
    float length;          // type 3: length of the primitive
};
static_assert(sizeof(GPULight) == 96);

// Whether a ray needs wavelengths to interact with the material: dispersion,
// or a coloured response (all-zero coefficients mean neutral).
static bool depends_on_wavelength(const Material& m) {
    return m.cauchy_b != 0.0f || m.spectral_c0 != 0.0f || m.spectral_c1 != 0.0f || m.spectral_c2 != 0.0f;
}

// Sigmoid spectral response, as spectral_response in trace.comp.
static float spectral_response(float nm, const Vec3& c) {
    if (c.r == 0.0f && c.g == 0.0f && c.b == 0.0f)
        return 1.0f;
    const float t = (nm - 380.0f) / 400.0f;
    const float x = c.r + c.g * t + c.b * t * t;
    return 0.5f + x / (2.0f * std::sqrt(1.0f + x * x));
}

// Traced segment record: p0, p1, colour at p0, colour at p1 (see trace.comp).
static constexpr size_t kLineSegBytes = 40;

// A material bounds a medium when light passes through it and it bends or
// absorbs that light. Other transmitting materials are thin surfaces.
static bool bounds_medium(const Material& m) {
    return m.transmission > 0.0f && (m.ior != 1.0f || m.cauchy_b != 0.0f || m.absorption > 0.0f);
}

// ─── Renderer implementation ─────────────────────────────────────────

Renderer::~Renderer() { shutdown(); }

bool Renderer::init(int width, int height, bool half_float, bool line_space) {
    width_ = width;
    height_ = height;
    half_precision_ = half_float;
    line_space_ = line_space;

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

    if (!create_framebuffers())
        return false;
    if (!create_trace_shader())
        return false;
    if (!create_line_shader())
        return false;
    if (!create_fill_shader())
        return false;
    if (!create_pp_shader())
        return false;
    if (!create_compute_shader())
        return false;

    create_wavelength_lut();

    // Empty VAO for instanced line drawing (data comes from SSBO)
    glGenVertexArrays(1, &line_vao_);

    // Post-process VAO (fullscreen triangle via gl_VertexID)
    glGenVertexArrays(1, &pp_vao_);

    rgba_buffer_.resize(width * height * 4);

    // GPU frame analyser — compile analysis.comp + allocate its SSBOs
    // now that the GL context is current. Non-fatal if it fails: rendering
    // continues, but FrameAnalysis calls return zeroed analysis.
    if (!analyzer_.init()) {
        std::cerr << "Renderer: GpuImageAnalyzer init failed (analysis disabled)\n";
    }

    create_linespace();

    return true;
}

void Renderer::resize(int width, int height) {
    if (width == width_ && height == height_) return;
    glFinish();
    delete_framebuffers();
    width_ = width;
    height_ = height;
    if (!create_framebuffers())
        std::cerr << "Renderer: framebuffer recreation failed on resize\n";
    create_linespace();
    rgba_buffer_.resize(width * height * 4);
}

void Renderer::shutdown() {
    linespace_.reset();
    analyzer_.shutdown();
    delete_framebuffers();

    auto del_prog = [](GLuint& p) {
        if (p) { glDeleteProgram(p); p = 0; }
    };
    del_prog(trace_program_);
    del_prog(line_program_);
    del_prog(fill_program_);
    del_prog(pp_program_);
    del_prog(max_compute_);

    auto del_buf = [](GLuint& b) {
        if (b) { glDeleteBuffers(1, &b); b = 0; }
    };
    del_buf(circle_ssbo_);
    del_buf(segment_ssbo_);
    del_buf(conic_ssbo_);
    del_buf(ellipse_ssbo_);
    del_buf(material_ssbo_);
    del_buf(region_ssbo_);
    del_buf(light_ssbo_);
    del_buf(light_weights_ssbo_);
    del_buf(output_ssbo_);
    del_buf(draw_cmd_buffer_);
    del_buf(max_ssbo_);
    del_buf(fill_vbo_);

    auto del_vao = [](GLuint& v) {
        if (v) { glDeleteVertexArrays(1, &v); v = 0; }
    };
    del_vao(line_vao_);
    del_vao(fill_vao_);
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
    glTexImage2D(GL_TEXTURE_2D, 0, half_precision_ ? GL_RGB16F : GL_RGB32F,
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

    // Fill texture (RGB16F for shape interior fills, sampled in post-process)
    glGenTextures(1, &fill_texture_);
    glBindTexture(GL_TEXTURE_2D, fill_texture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB16F, width_, height_, 0, GL_RGB, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &fill_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fill_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fill_texture_, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        std::cerr << "Fill FBO incomplete\n";
        return false;
    }

    // Multisample fill renderbuffer (4x MSAA for antialiased fill edges)
    glGenRenderbuffers(1, &fill_ms_rbo_);
    glBindRenderbuffer(GL_RENDERBUFFER, fill_ms_rbo_);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGB16F, width_, height_);

    glGenFramebuffers(1, &fill_ms_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fill_ms_fbo_);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, fill_ms_rbo_);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        std::cerr << "Fill MSAA FBO incomplete\n";
        return false;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return true;
}

void Renderer::delete_framebuffers() {
    if (fbo_) { glDeleteFramebuffers(1, &fbo_); fbo_ = 0; }
    if (display_fbo_) { glDeleteFramebuffers(1, &display_fbo_); display_fbo_ = 0; }
    if (fill_fbo_) { glDeleteFramebuffers(1, &fill_fbo_); fill_fbo_ = 0; }
    if (fill_ms_fbo_) { glDeleteFramebuffers(1, &fill_ms_fbo_); fill_ms_fbo_ = 0; }
    if (fill_ms_rbo_) { glDeleteRenderbuffers(1, &fill_ms_rbo_); fill_ms_rbo_ = 0; }
    if (float_texture_) { glDeleteTextures(1, &float_texture_); float_texture_ = 0; }
    if (display_texture_) { glDeleteTextures(1, &display_texture_); display_texture_ = 0; }
    if (fill_texture_) { glDeleteTextures(1, &fill_texture_); fill_texture_ = 0; }
}

bool Renderer::create_trace_shader() {
    GLuint cs = compile_shader(GL_COMPUTE_SHADER, trace_comp);
    if (!cs) return false;
    trace_program_ = link_compute(cs);
    if (!trace_program_) return false;

    const auto sobol = sobol_directions();
    glUseProgram(trace_program_);
    glUniform1uiv(glGetUniformLocation(trace_program_, "uSobol"), 96, sobol.data());
    glUseProgram(0);
    return true;
}

bool Renderer::create_line_shader() {
    GLuint v = compile_shader(GL_VERTEX_SHADER, line_vert);
    GLuint f = compile_shader(GL_FRAGMENT_SHADER, line_frag);
    if (!v || !f) return false;
    line_program_ = link_program(v, f);
    if (!line_program_) return false;
    loc_resolution_ = glGetUniformLocation(line_program_, "uResolution");
    loc_thickness_ = glGetUniformLocation(line_program_, "uThickness");
    line_loc_bounds_min_ = glGetUniformLocation(line_program_, "uBoundsMin");
    line_loc_view_scale_ = glGetUniformLocation(line_program_, "uViewScale");
    line_loc_view_offset_ = glGetUniformLocation(line_program_, "uViewOffset");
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
    GLuint f = compile_shader(GL_FRAGMENT_SHADER, postprocess_frag);
    if (!v || !f) return false;
    pp_program_ = link_program(v, f);
    if (!pp_program_) return false;
    loc_max_val_ = glGetUniformLocation(pp_program_, "uMaxVal");
    loc_exposure_ = glGetUniformLocation(pp_program_, "uExposureMult");
    loc_contrast_ = glGetUniformLocation(pp_program_, "uContrast");
    loc_inv_gamma_ = glGetUniformLocation(pp_program_, "uInvGamma");
    loc_tonemap_ = glGetUniformLocation(pp_program_, "uToneMapOp");
    loc_white_point_ = glGetUniformLocation(pp_program_, "uWhitePoint");
    loc_float_tex_ = glGetUniformLocation(pp_program_, "uFloatTexture");
    loc_ambient_ = glGetUniformLocation(pp_program_, "uAmbient");
    loc_background_ = glGetUniformLocation(pp_program_, "uBackground");
    loc_opacity_ = glGetUniformLocation(pp_program_, "uOpacity");
    loc_saturation_ = glGetUniformLocation(pp_program_, "uSaturation");
    loc_vignette_ = glGetUniformLocation(pp_program_, "uVignette");
    loc_vignette_radius_ = glGetUniformLocation(pp_program_, "uVignetteRadius");
    loc_vignette_center_ = glGetUniformLocation(pp_program_, "uVignetteCenter");
    loc_vignette_inv_size_ = glGetUniformLocation(pp_program_, "uVignetteInvSize");
    loc_vignette_x_scale_ = glGetUniformLocation(pp_program_, "uVignetteXScale");
    loc_temperature_ = glGetUniformLocation(pp_program_, "uTemperature");
    loc_highlights_ = glGetUniformLocation(pp_program_, "uHighlights");
    loc_shadows_ = glGetUniformLocation(pp_program_, "uShadows");
    loc_hue_rot_ = glGetUniformLocation(pp_program_, "uHueRot");
    loc_grain_ = glGetUniformLocation(pp_program_, "uGrain");
    loc_grain_seed_ = glGetUniformLocation(pp_program_, "uGrainSeed");
    loc_chromatic_aberration_ = glGetUniformLocation(pp_program_, "uChromaticAberration");
    loc_fill_tex_ = glGetUniformLocation(pp_program_, "uFillTexture");
    return true;
}

bool Renderer::create_compute_shader() {
    GLuint cs = compile_shader(GL_COMPUTE_SHADER, max_reduce_comp);
    if (!cs) return false;
    max_compute_ = link_compute(cs);
    if (!max_compute_) return false;

    max_loc_input_texture_ = glGetUniformLocation(max_compute_, "uInputTexture");
    max_loc_tex_size_ = glGetUniformLocation(max_compute_, "uTexSize");

    glGenBuffers(1, &max_ssbo_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, max_ssbo_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(uint32_t), nullptr, GL_DYNAMIC_READ);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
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

float Renderer::compute_max_gpu(float percentile) {
    flush_linespace();
    // CPU readback via glReadPixels — the only reliable path on NVIDIA EGL.
    // texelFetch and glGetTexImage return stale/zero data after many
    // additive-blend draw operations (documented NVIDIA driver quirk).
    glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    std::vector<float> buf(width_ * height_ * 4);
    glReadPixels(0, 0, width_, height_, GL_RGBA, GL_FLOAT, buf.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    // Always compute the true max (for last_max_ / metadata).
    float max_val = 0.0f;
    for (size_t i = 0; i < buf.size(); i += 4) {
        max_val = std::max(max_val, buf[i]);
        max_val = std::max(max_val, buf[i + 1]);
        max_val = std::max(max_val, buf[i + 2]);
    }
    last_max_ = max_val;

    if (percentile >= 1.0f)
        return max_val;

    // Percentile path: collect per-pixel RGB max (non-zero only),
    // use nth_element (O(n) average).
    std::vector<float> lum;
    lum.reserve(width_ * height_);
    for (size_t i = 0; i < buf.size(); i += 4) {
        float v = std::max({buf[i], buf[i + 1], buf[i + 2]});
        if (v > 0.0f) lum.push_back(v);
    }
    if (lum.empty()) return 0.0f;
    size_t idx = std::min((size_t)(percentile * (double)(lum.size() - 1)), lum.size() - 1);
    std::nth_element(lum.begin(), lum.begin() + (ptrdiff_t)idx, lum.end());
    return lum[idx];
}

float Renderer::compute_current_max() {
    return compute_max_gpu(1.0f);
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
    last_trace_dispatches_ = 0;
    ++trace_generation_;
}

// ─── Scene upload ────────────────────────────────────────────────────

void Renderer::upload_scene(const Scene& scene, const Bounds& bounds) {
    std::vector<GPUCircle> circles;
    std::vector<GPUSegment> segs;
    std::vector<GPUConic> conics;
    std::vector<GPUEllipse> gpu_ellipses;

    // One GPU material per authored material in use; primitives refer to it
    // by index.
    std::vector<GPUMaterial> gpu_materials;
    std::map<std::string, uint32_t, std::less<>> material_index;
    auto material_of = [&](std::string_view id) -> uint32_t {
        if (auto it = material_index.find(id); it != material_index.end())
            return it->second;
        const Material& m = resolve_material_id(id, scene.materials);
        gpu_materials.push_back({m.ior, m.roughness, m.metallic, m.transmission, m.absorption, m.cauchy_b, m.albedo,
                                 bounds_medium(m) ? 1.0f : 0.0f, m.spectral_c0, m.spectral_c1, m.spectral_c2,
                                 depends_on_wavelength(m) ? 1.0f : 0.0f});
        const auto index = static_cast<uint32_t>(gpu_materials.size() - 1);
        material_index.emplace(std::string(id), index);
        return index;
    };

    // Collect all world-space shapes (ungrouped + transformed group shapes)
    std::vector<Shape> all_shapes(scene.shapes.begin(), scene.shapes.end());
    std::vector<int> group_of(all_shapes.size(), -1);
    for (size_t g = 0; g < scene.groups.size(); ++g)
        for (const auto& shape : scene.groups[g].shapes) {
            all_shapes.push_back(transform_shape(shape, scene.groups[g].transform));
            group_of.push_back((int)g);
        }

    // The regions that media fill, for a ray to find which it starts inside.
    std::vector<GPURegion> regions;
    std::vector<Bounds> region_box; // of an open region's primitives, for want of its area
    std::vector<bool> region_open;

    // A ray tracks the regions it is inside (trace.comp). A closed shape is a
    // region of its own; open primitives bound one together when they share
    // a material and a group, which is how a lens is built from two arcs.
    std::map<std::pair<int, uint32_t>, uint32_t> open_regions;

    // Primitives of emissive shapes: each shines from its own surface.
    struct Emitter {
        uint32_t prim;
        float length;
        float intensity;
        int32_t interior;
        LightSpectrum spectrum;
    };
    std::vector<Emitter> emitters;

    for (size_t shape_index = 0; shape_index < all_shapes.size(); ++shape_index) {
        const Shape& shape = all_shapes[shape_index];
        const uint32_t material_index_of_shape = material_of(shape_material_id(shape));
        const bool closed = std::visit(overloaded{
            [](const Circle&) { return true; },
            [](const Ellipse&) { return true; },
            [](const Polygon& p) { return p.vertices.size() >= 3; },
            [](const Path& p) { return p.closed; },
            [](const auto&) { return false; },
        }, shape);
        const bool bounds = gpu_materials[material_index_of_shape].medium > 0.5f;
        uint32_t region = 0;
        if (bounds) {
            // A closed shape is a region of its own; open primitives bound one together
            // when they share a material and a group, which is how a lens is built from two arcs.
            const auto found = closed ? open_regions.end()
                                      : open_regions.find({group_of[shape_index], material_index_of_shape});
            if (found != open_regions.end()) {
                region = found->second;
            } else {
                region = static_cast<uint32_t>(regions.size());
                regions.push_back({0u, 0.0f});
                region_box.push_back(shape_bounds(shape));
                region_open.push_back(!closed);
                if (!closed)
                    open_regions.emplace(std::pair{group_of[shape_index], material_index_of_shape}, region);
            }
            const Bounds box = shape_bounds(shape);
            Bounds& all = region_box[region];
            all = {{std::min(all.min.x, box.min.x), std::min(all.min.y, box.min.y)},
                   {std::max(all.max.x, box.max.x), std::max(all.max.y, box.max.y)}};
        }
        if (region >= kMaxRegions)
            throw std::runtime_error("Renderer: a scene can hold at most 1024 separate bodies of glass or other media");
        if (material_index_of_shape > kMaterialMask)
            throw std::runtime_error("Renderer: a scene can hold at most 32768 materials");
        const uint32_t material = material_index_of_shape | (bounds ? kBoundsMedium : 0u) | (region << 16);
        if (bounds) {
            // Which of two regions a ray starts inside is the inner one is decided by their
            // sizes: the area of a closed shape, the box around an open region's primitives.
            const float area = std::visit(overloaded{
                [](const Circle& c) { return PI * c.radius * c.radius; },
                [](const Ellipse& e) { return PI * e.semi_a * e.semi_b; },
                [&](const auto&) {
                    if (!closed)
                        return (region_box[region].max.x - region_box[region].min.x) *
                               (region_box[region].max.y - region_box[region].min.y);
                    const std::vector<Vec2> points = trace_outline(shape).flatten(64);
                    float twice = 0.0f;
                    for (size_t i = 0, j = points.size() - 1; i < points.size(); j = i++)
                        twice += points[j].x * points[i].y - points[i].x * points[j].y;
                    return std::abs(twice) * 0.5f;
                },
            }, shape);
            regions[region] = {material, area};
        }
        const Material& authored = resolve_material_id(shape_material_id(shape), scene.materials);
        const auto shines = [&](PrimitiveKind kind, size_t index, float length, int interior) {
            if (authored.emission > 0.0f && length > 0.0f)
                emitters.push_back({kind << 28 | (uint32_t)index, length, authored.emission * length, interior,
                                    light_spectrum_from_coeffs(authored.spectral_c0, authored.spectral_c1,
                                                               authored.spectral_c2)});
        };
        std::visit(overloaded{
            [&](const Circle& c) {
                if (!(c.radius > 0.0f))
                    return;
                circles.push_back({{c.center.x, c.center.y}, c.radius, material});
                shines(kCircle, circles.size() - 1, TWO_PI * c.radius, -1);
            },
            [&](const Ellipse& e) {
                if (!(e.semi_a > 0.0f) || !(e.semi_b > 0.0f))
                    return;
                const float cr = std::cos(e.rotation), sr = std::sin(e.rotation);
                gpu_ellipses.push_back({{e.center.x, e.center.y}, 1.0f / (e.semi_a * e.semi_a),
                                        1.0f / (e.semi_b * e.semi_b), cr, sr, material, 0.0f});
                shines(kEllipse, gpu_ellipses.size() - 1, shape_perimeter(shape), -1);
            },
            [&](const auto&) {
                const Outline outline = trace_outline(shape);
                for (const OutlinePiece& piece : outline.pieces) {
                    const int interior = outline.closed ? 1 : 0; // on the left of a counter-clockwise outline
                    if (piece.straight()) {
                        segs.push_back({{piece.p0.x, piece.p0.y}, {piece.p2.x, piece.p2.y}, material, 0.0f});
                        shines(kSegment, segs.size() - 1, piece.length(), interior);
                    } else {
                        conics.push_back({{piece.p0.x, piece.p0.y}, {piece.p1.x, piece.p1.y},
                                          {piece.p2.x, piece.p2.y}, piece.w, material});
                        shines(kConic, conics.size() - 1, piece.length(), interior);
                    }
                }
            },
        }, shape);

    }

    // Collect all world-space lights (ungrouped + transformed group lights)
    std::vector<Light> all_lights(scene.lights.begin(), scene.lights.end());
    for (const auto& group : scene.groups)
        for (const auto& light : group.lights)
            all_lights.push_back(transform_light(light, group.transform));

    std::vector<GPULight> gpu_lights;
    std::vector<float> cum_weights;
    float total = 0.0f;

    // Rebuild the LightRef cache for frame analysis. Only point lights
    // contribute circles; segment/projector lights and shape emissions don't
    // produce a single focal spot in screen space.
    light_refs_.clear();
    last_upload_bounds_ = bounds;

    // What every kind of light shares: its spectrum and its share of the rays.
    const auto add_light = [&](GPULight gl, const LightSpectrum& spectrum) {
        gl.wavelength_min = spectrum.wavelength_min;
        gl.wavelength_max = spectrum.wavelength_max;
        gl.spectrum_type = static_cast<uint32_t>(spectrum.type);
        gl.spectral_c0 = spectrum.spectral_c0;
        gl.spectral_c1 = spectrum.spectral_c1;
        gl.spectral_c2 = spectrum.spectral_c2;

        // The colour of everything the light emits: the mean over its range,
        // which is what the tracer's wavelengths average to.
        const bool coloured = spectrum.type == LightSpectrumType::Color;
        const float lo = coloured ? 380.0f : spectrum.wavelength_min;
        const float hi = coloured ? 780.0f : spectrum.wavelength_max;
        const Vec3 coeffs{spectrum.spectral_c0, spectrum.spectral_c1, spectrum.spectral_c2};
        constexpr int kSteps = 256;
        double sum[3] = {0.0, 0.0, 0.0};
        for (int i = 0; i < kSteps; ++i) {
            const float nm = lo + (hi - lo) * ((float)i + 0.5f) / (float)kSteps;
            const Vec3 c = wavelength_to_wxyz(nm);
            const float e = coloured ? spectral_response(nm, coeffs) : 1.0f;
            sum[0] += e * c.r; sum[1] += e * c.g; sum[2] += e * c.b;
        }
        for (int c = 0; c < 3; ++c)
            gl.whole[c] = (float)(sum[c] / kSteps);

        total += gl.intensity;
        cum_weights.push_back(total);
        gpu_lights.push_back(gl);
    };

    for (const Light& light : all_lights) {
        GPULight gl{};
        gl.from = -1;
        LightSpectrum spectrum;
        std::visit(overloaded{
            [&](const PointLight& l) {
                gl.type = 0;
                gl.intensity = l.intensity;
                gl.pos_a[0] = l.position.x; gl.pos_a[1] = l.position.y;
                spectrum = effective_light_spectrum(l);
                light_refs_.push_back(LightRef{l.id, l.position.x, l.position.y});
            },
            [&](const SegmentLight& l) {
                gl.type = 1;
                gl.intensity = l.intensity;
                gl.pos_a[0] = l.a.x; gl.pos_a[1] = l.a.y;
                gl.pos_b[0] = l.b.x; gl.pos_b[1] = l.b.y;
                spectrum = effective_light_spectrum(l);
            },
            [&](const ProjectorLight& l) {
                gl.type = 2;
                gl.profile = static_cast<uint32_t>(l.profile);
                gl.intensity = l.intensity;
                gl.softness = l.softness;
                gl.pos_a[0] = l.position.x; gl.pos_a[1] = l.position.y;
                gl.pos_b[0] = (l.source == ProjectorSource::Ball) ? 1.0f : 0.0f;
                Vec2 d = l.direction.normalized();
                gl.dir[0] = d.x; gl.dir[1] = d.y;
                gl.spread = l.spread * 0.5f; // store half-angle
                gl.source_radius = l.source_radius;
                spectrum = effective_light_spectrum(l);
            },
        }, light);
        add_light(gl, spectrum);
    }
    for (const Emitter& e : emitters) {
        GPULight gl{};
        gl.type = 3;
        gl.intensity = e.intensity;
        gl.from = (int32_t)e.prim;
        gl.interior = e.interior;
        gl.length = e.length;
        add_light(gl, e.spectrum);
    }

    // Ends of pieces from different shapes that were meant to be one point,
    // such as the two arcs of a lens, differ by rounding. They are made the
    // same point, so that the tracer treats the join like one within a shape.
    {
        std::vector<float*> ends; // each the x of an (x, y) pair
        for (GPUSegment& g : segs) {
            ends.push_back(g.a);
            ends.push_back(g.b);
        }
        for (GPUConic& g : conics) {
            ends.push_back(g.p0);
            ends.push_back(g.p2);
        }
        float size = 0.0f;
        for (const float* e : ends)
            size = std::max({size, std::abs(e[0]), std::abs(e[1])});
        const float rounding = 8.0f * std::numeric_limits<float>::epsilon() * size;
        std::sort(ends.begin(), ends.end(), [](const float* a, const float* b) { return a[0] < b[0]; });
        for (size_t i = 0; i < ends.size(); ++i)
            for (size_t j = i + 1; j < ends.size() && ends[j][0] - ends[i][0] <= rounding; ++j)
                if (std::abs(ends[j][1] - ends[i][1]) <= rounding) {
                    ends[j][0] = ends[i][0];
                    ends[j][1] = ends[i][1];
                }
    }

    // Open primitives enclose something only if together they close: every end
    // is then the end of an even number of them. Otherwise the region has no
    // inside for a ray to start in, which a negative area says.
    {
        std::vector<std::map<std::pair<float, float>, int>> ends(regions.size());
        const auto note = [&](uint32_t word, const float* a, const float* b) {
            const uint32_t region = word >> 16;
            if ((word & kBoundsMedium) && region_open[region]) {
                ++ends[region][{a[0], a[1]}];
                ++ends[region][{b[0], b[1]}];
            }
        };
        for (const GPUSegment& g : segs)
            note(g.material, g.a, g.b);
        for (const GPUConic& g : conics)
            note(g.material, g.p0, g.p2);
        for (size_t r = 0; r < regions.size(); ++r)
            if (region_open[r] && !std::all_of(ends[r].begin(), ends[r].end(),
                                               [](const auto& end) { return end.second % 2 == 0; }))
                regions[r].area = -1.0f;
    }

    num_circles_ = (int)circles.size();
    num_segments_ = (int)segs.size();
    num_conics_ = (int)conics.size();
    num_ellipses_ = (int)gpu_ellipses.size();
    num_lights_ = (int)gpu_lights.size();
    records_per_piece_ = 1;
    for (const GPUMaterial& m : gpu_materials)
        if (m.medium > 0.5f && m.absorption > 0.0f &&
            (m.spectral_c0 != 0.0f || m.spectral_c1 != 0.0f || m.spectral_c2 != 0.0f))
            records_per_piece_ = 4;
    total_light_intensity_ = total;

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
    upload(ellipse_ssbo_, gpu_ellipses.data(), gpu_ellipses.size() * sizeof(GPUEllipse));
    upload(light_ssbo_, gpu_lights.data(), gpu_lights.size() * sizeof(GPULight));
    upload(light_weights_ssbo_, cum_weights.data(), cum_weights.size() * sizeof(float));
    upload(material_ssbo_, gpu_materials.data(), gpu_materials.size() * sizeof(GPUMaterial));
    upload(region_ssbo_, regions.data(), regions.size() * sizeof(GPURegion));
    num_regions_ = (int)regions.size();

    update_viewport(bounds);
}

// ─── Viewport update ────────────────────────────────────────────────

void Renderer::update_viewport(const Bounds& bounds) {
    auto vp = compute_viewport_xform(bounds, width_, height_);
    viewport_scale_ = vp.scale;
    viewport_offset_x_ = vp.offset_x;
    viewport_offset_y_ = vp.offset_y;
    last_upload_bounds_ = bounds;
}

// ─── Fill pass (shape interiors) ────────────────────────────────────

void Renderer::upload_fills(const Scene& scene, const Bounds& bounds) {
    // CPU-side vertex struct
    struct FillVertex {
        float pos[2];
        float color[3];
    };
    std::vector<FillVertex> vertices;

    // Resolve fill color for a material; returns nullopt if shape should not be filled.
    struct FillColor { float r, g, b; };
    auto resolve_fill = [&](std::string_view material_id) -> std::optional<FillColor> {
        const Material& mat = resolve_material_id(material_id, scene.materials);
        if (mat.fill <= 0.0f) return std::nullopt;
        Vec3 rgb = spectral_fill_rgb(mat.spectral_c0, mat.spectral_c1, mat.spectral_c2);
        return FillColor{rgb.r * mat.fill, rgb.g * mat.fill, rgb.b * mat.fill};
    };

    std::vector<Shape> all_shapes(scene.shapes.begin(), scene.shapes.end());
    for (const auto& group : scene.groups)
        for (const auto& shape : group.shapes)
            all_shapes.push_back(transform_shape(shape, group.transform));

    for (const auto& shape : all_shapes) {
        std::visit(overloaded{
            [&](const Circle& c) {
                auto fc = resolve_fill(c.material_id);
                if (!fc) return;
                float fr = fc->r, fg = fc->g, fb = fc->b;
                // 64-vertex fan from center
                constexpr int N = 64;
                for (int i = 0; i < N; ++i) {
                    float a0 = TWO_PI * i / N;
                    float a1 = TWO_PI * (i + 1) / N;
                    vertices.push_back({{c.center.x, c.center.y}, {fr, fg, fb}});
                    vertices.push_back({{c.center.x + c.radius * cosf(a0), c.center.y + c.radius * sinf(a0)}, {fr, fg, fb}});
                    vertices.push_back({{c.center.x + c.radius * cosf(a1), c.center.y + c.radius * sinf(a1)}, {fr, fg, fb}});
                }
            },
            [&](const Polygon& p) {
                if (p.vertices.size() < 3) return;
                auto fc = resolve_fill(p.material_id);
                if (!fc) return;
                float fr = fc->r, fg = fc->g, fb = fc->b;

                constexpr int ARC_SAMPLES = 8;
                std::vector<Vec2> boundary = polygon_fill_boundary(p, ARC_SAMPLES);
                std::vector<uint32_t> tris = triangulate_simple_polygon(boundary);
                for (size_t i = 0; i + 2 < tris.size(); i += 3) {
                    const Vec2& a = boundary[tris[i]];
                    const Vec2& b = boundary[tris[i + 1]];
                    const Vec2& c = boundary[tris[i + 2]];
                    vertices.push_back({{a.x, a.y}, {fr, fg, fb}});
                    vertices.push_back({{b.x, b.y}, {fr, fg, fb}});
                    vertices.push_back({{c.x, c.y}, {fr, fg, fb}});
                }
            },
            [&](const Ellipse& e) {
                auto fc = resolve_fill(e.material_id);
                if (!fc) return;
                float fr = fc->r, fg = fc->g, fb = fc->b;
                float cr = cosf(e.rotation), sr = sinf(e.rotation);
                constexpr int N = 64;
                for (int i = 0; i < N; ++i) {
                    float a0 = TWO_PI * i / N;
                    float a1 = TWO_PI * (i + 1) / N;
                    auto ellipse_point = [&](float angle) -> Vec2 {
                        float lx = e.semi_a * cosf(angle), ly = e.semi_b * sinf(angle);
                        return {e.center.x + lx * cr - ly * sr, e.center.y + lx * sr + ly * cr};
                    };
                    Vec2 p0 = ellipse_point(a0), p1 = ellipse_point(a1);
                    vertices.push_back({{e.center.x, e.center.y}, {fr, fg, fb}});
                    vertices.push_back({{p0.x, p0.y}, {fr, fg, fb}});
                    vertices.push_back({{p1.x, p1.y}, {fr, fg, fb}});
                }
            },
            [&](const auto&) {} // Segment, Arc, Bezier: no fillable interior
        }, shape);
    }

    fill_vertex_count_ = (int)vertices.size();

    // Upload VBO
    if (!fill_vbo_) glGenBuffers(1, &fill_vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, fill_vbo_);
    glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(FillVertex),
                 vertices.empty() ? nullptr : vertices.data(), GL_STATIC_DRAW);

    // Setup VAO
    if (!fill_vao_) glGenVertexArrays(1, &fill_vao_);
    glBindVertexArray(fill_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, fill_vbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(FillVertex), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(FillVertex), (void*)(2 * sizeof(float)));
    glBindVertexArray(0);

    // Draw fills into fill texture
    redraw_fills(bounds);
}

void Renderer::redraw_fills(const Bounds& bounds) {
    if (!fill_ms_fbo_ || !fill_fbo_) return;

    // Clear both FBOs (prevents stale data when scene changes)
    glBindFramebuffer(GL_FRAMEBUFFER, fill_ms_fbo_);
    glViewport(0, 0, width_, height_);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glBindFramebuffer(GL_FRAMEBUFFER, fill_fbo_);
    glClear(GL_COLOR_BUFFER_BIT);

    if (fill_vertex_count_ <= 0) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return;
    }

    // Render fills into MSAA FBO (4x antialiasing)
    glBindFramebuffer(GL_FRAMEBUFFER, fill_ms_fbo_);
    auto vp = compute_viewport_xform(bounds, width_, height_);

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);

    glUseProgram(fill_program_);
    glUniform2f(fill_loc_bounds_min_, bounds.min.x, bounds.min.y);
    glUniform2f(fill_loc_view_scale_, vp.scale, vp.scale);
    glUniform2f(fill_loc_view_offset_, vp.offset_x, vp.offset_y);
    glUniform2f(fill_loc_resolution_, (float)width_, (float)height_);

    glBindVertexArray(fill_vao_);
    glDrawArrays(GL_TRIANGLES, 0, fill_vertex_count_);
    glBindVertexArray(0);

    glDisable(GL_BLEND);

    // Resolve MSAA → regular fill texture for post-process sampling
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fill_ms_fbo_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fill_fbo_);
    glBlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_,
                      GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// ─── GPU trace + draw ────────────────────────────────────────────────

void Renderer::trace_and_draw(const TraceConfig& cfg) {
    trace_and_draw_multi(cfg, 1);
}

void Renderer::trace_and_draw_multi(const TraceConfig& cfg, int num_dispatches) {
    trace(cfg, num_dispatches);
    draw_trace_output(output_ssbo_, draw_cmd_buffer_, last_trace_capacity_, last_trace_rays_, cfg.intensity);
}

void Renderer::read_segments(std::vector<float>& out) {
    out.clear();
    if (!output_ssbo_ || !draw_cmd_buffer_ || last_trace_rays_ <= 0)
        return;
    finish();
    uint32_t cmd[4] = {};
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, draw_cmd_buffer_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(cmd), cmd);
    const size_t count = std::min<size_t>(cmd[1], last_trace_capacity_);
    out.resize(count * 10);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, output_ssbo_);
    if (count > 0)
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, (GLsizeiptr)(count * kLineSegBytes), out.data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    const float power = last_trace_intensity_ * total_light_intensity_;
    const float scale = power > 0.0f ? 1.0f / power : 0.0f;
    for (size_t i = 0; i < count; ++i) {
        float* v = &out[i * 10];
        v[4] = std::fabs(v[4]); // its sign marks the first piece of a ray from a point source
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

    // Initialize draw indirect command buffer
    if (!draw_cmd_buffer_) {
        glGenBuffers(1, &draw_cmd_buffer_);
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, draw_cmd_buffer_);
        uint32_t cmd[4] = {6, 0, 0, 0};
        glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(cmd), cmd, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
    }

    // Reset instance count to 0
    uint32_t zero = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, draw_cmd_buffer_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, sizeof(uint32_t), sizeof(uint32_t), &zero);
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

    glUseProgram(trace_program_);
    const auto uniform = [this](const char* name) { return glGetUniformLocation(trace_program_, name); };
    glUniform1ui(uniform("uNumCircles"), num_circles_);
    glUniform1ui(uniform("uNumSegments"), num_segments_);
    glUniform1ui(uniform("uNumConics"), num_conics_);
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
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, draw_cmd_buffer_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, light_weights_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, conic_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, ellipse_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, material_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, region_ssbo_);

    glDispatchCompute((GLuint)((rays + 63u) / 64u), 1, 1);
    batch_counter_ += (uint32_t)num_dispatches;
    last_trace_dispatches_ = num_dispatches;
    last_trace_rays_ = (int64_t)rays;
    total_rays_ += last_trace_rays_;
    ++trace_generation_;

    // Final barrier before draw (need command barrier for indirect draw)
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);

    last_trace_intensity_ = cfg.intensity;
    last_trace_capacity_ = max_segs;
}

void Renderer::finish() {
    glFinish();
    if ((GLEW_VERSION_4_5 || GLEW_KHR_robustness) && glGetGraphicsResetStatus() != GL_NO_ERROR)
        throw std::runtime_error("Renderer: the GPU reset the rendering context; the frame is lost");
}

void Renderer::draw_trace_output_from(const Renderer& source) {
    if (source.last_trace_rays_ <= 0 || source.last_trace_dispatches_ <= 0)
        return;
    draw_trace_output(source.output_ssbo_, source.draw_cmd_buffer_, source.max_output_segments_,
                      source.last_trace_rays_, source.last_trace_intensity_);
    batch_counter_ += static_cast<uint32_t>(source.last_trace_dispatches_);
    total_rays_ += source.last_trace_rays_;
}

void Renderer::create_linespace() {
    linespace_.reset();
    if (!line_space_)
        return;
    auto ls = std::make_unique<LineSpace>();
    if (ls->init(width_, height_))
        linespace_ = std::move(ls);
    else
        std::cerr << "Renderer: line-space accumulation is unavailable at " << width_ << "x" << height_
                  << " on this GPU; drawing quads instead (slower, slightly blurrier)\n";
}

void Renderer::flush_linespace() {
    if (linespace_ && linespace_->pending())
        linespace_->resolve(fbo_);
}

void Renderer::draw_trace_output(GLuint output_ssbo, GLuint draw_cmd_buffer, size_t capacity, int64_t rays,
                                 float intensity) {
    if (output_ssbo == 0 || draw_cmd_buffer == 0)
        return;

    if (linespace_) {
        if (linespace_->must_resolve_before(rays, intensity))
            linespace_->resolve(fbo_);
        const LineSpace::View view{last_upload_bounds_.min.x, last_upload_bounds_.min.y, viewport_scale_,
                                   viewport_offset_x_, viewport_offset_y_};
        linespace_->deposit(output_ssbo, draw_cmd_buffer, capacity, view, intensity, rays);
        return;
    }

    // ── Single draw for all supplied segments ──
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, width_, height_);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);

    glUseProgram(line_program_);
    glUniform2f(loc_resolution_, (float)width_, (float)height_);
    glUniform1f(loc_thickness_, 1.5f);
    glUniform2f(line_loc_bounds_min_, last_upload_bounds_.min.x, last_upload_bounds_.min.y);
    glUniform2f(line_loc_view_scale_, viewport_scale_, viewport_scale_);
    glUniform2f(line_loc_view_offset_, viewport_offset_x_, viewport_offset_y_);

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, output_ssbo);
    glBindVertexArray(line_vao_);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, draw_cmd_buffer);
    glDrawArraysIndirect(GL_TRIANGLES, nullptr);

    glBindVertexArray(0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, 0);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// ─── Post-processing (unchanged logic) ───────────────────────────────

void Renderer::update_display(const PostProcess& pp, float display_aspect, const VignetteFrame* vignette_frame) {
    flush_linespace();
    // Only do the expensive glReadPixels + CPU scan when Max normalization
    // actually needs it.  Other modes compute their divisor without GPU readback.
    // compute_current_max() is still available on demand (e.g. GUI "Capture Ref").
    // Resolution-independence correction
    //
    // Line segments are rasterized with a fixed pixel-space width (1.5 px).
    // This means per-pixel accumulated energy scales as  N / viewport_scale
    // (more pixels → each pixel captures a narrower world-space cross-section
    // of the light field).  Modes that use an external divisor (Rays, Fixed,
    // Off) must compensate by dividing the divisor by viewport_scale so that
    // the displayed brightness is independent of canvas resolution and camera
    // zoom.  Max mode is already self-normalizing (both numerator and
    // denominator carry the same 1/scale factor, which cancels).
    float scale = (viewport_scale_ > 0.0f) ? viewport_scale_ : 1.0f;

    float divisor;
    switch (pp.normalize) {
    case NormalizeMode::Max: {
        float pct_val = compute_max_gpu(pp.normalize_pct);
        divisor = (pct_val < 1e-6f) ? 1.0f : pct_val;
        break;
    }
    case NormalizeMode::Rays:
        divisor = (total_rays_ > 0) ? (float)total_rays_ / scale : 1.0f;
        break;
    case NormalizeMode::Fixed:
        divisor = (pp.normalize_ref > 0.0f) ? pp.normalize_ref / scale : 1.0f;
        break;
    case NormalizeMode::Off:
    default:
        divisor = 1.0f / scale;
        break;
    }

    float exposure_mult = std::pow(2.0f, pp.exposure);
    float inv_gamma = 1.0f / pp.gamma;
    float aspect = display_aspect > 0.0f
        ? display_aspect
        : ((width_ > 0 && height_ > 0) ? (float)width_ / (float)height_ : 1.0f);
    VignetteFrame full_frame{};
    full_frame.x_scale = aspect;
    const VignetteFrame& vf = vignette_frame ? *vignette_frame : full_frame;

    glBindFramebuffer(GL_FRAMEBUFFER, display_fbo_);
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    glUseProgram(pp_program_);
    glUniform1f(loc_max_val_, divisor);
    glUniform1f(loc_exposure_, exposure_mult);
    glUniform1f(loc_contrast_, pp.contrast);
    glUniform1f(loc_inv_gamma_, inv_gamma);
    glUniform1i(loc_tonemap_, (int)pp.tonemap);
    glUniform1f(loc_white_point_, pp.white_point);
    glUniform1f(loc_ambient_, pp.ambient);
    glUniform3f(loc_background_, pp.background[0], pp.background[1], pp.background[2]);
    glUniform1f(loc_opacity_, pp.opacity);
    glUniform1f(loc_saturation_, pp.saturation);
    glUniform1f(loc_vignette_, pp.vignette);
    glUniform1f(loc_vignette_radius_, pp.vignette_radius);
    glUniform2f(loc_vignette_center_, vf.center[0], vf.center[1]);
    glUniform2f(loc_vignette_inv_size_, vf.inv_size[0], vf.inv_size[1]);
    glUniform1f(loc_vignette_x_scale_, vf.x_scale);
    glUniform1f(loc_temperature_, pp.temperature);
    glUniform1f(loc_highlights_, pp.highlights);
    glUniform1f(loc_shadows_, pp.shadows);
    // Precompute hue rotation matrix on CPU (Rodrigues' formula around (1,1,1)/sqrt(3))
    {
        float angle = pp.hue_shift * 3.14159265f / 180.0f;
        float cosA = std::cos(angle);
        float sinA = std::sin(angle);
        float k = (1.0f - cosA) / 3.0f;
        float s = sinA * 0.57735026919f; // 1/sqrt(3)
        // Column-major for OpenGL
        float hue_rot[9] = {
            cosA + k, k + s, k - s,
            k - s, cosA + k, k + s,
            k + s, k - s, cosA + k,
        };
        glUniformMatrix3fv(loc_hue_rot_, 1, GL_FALSE, hue_rot);
    }
    glUniform1f(loc_grain_, pp.grain);
    glUniform1i(loc_grain_seed_, pp.grain_seed);
    glUniform1f(loc_chromatic_aberration_, pp.chromatic_aberration);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, float_texture_);
    glUniform1i(loc_float_tex_, 0);
    // Row-major on the CPU, column-major in GL: transpose on upload.
    glUniformMatrix3fv(glGetUniformLocation(pp_program_, "uToRGB"), 1, GL_TRUE, wxyz_to_rgb_matrix());

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, fill_texture_);
    glUniform1i(loc_fill_tex_, 1);

    glBindVertexArray(pp_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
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

void Renderer::read_pixels(std::vector<uint8_t>& out_rgb, const PostProcess& pp, float display_aspect,
                           const VignetteFrame* vignette_frame, ImageStats* out_metrics,
                           FrameAnalysis* out_analysis) {
    update_display(pp, display_aspect, vignette_frame);
    FrameAnalysis analysis_scratch{};
    const bool want_analysis = (out_analysis != nullptr) || (out_metrics != nullptr);
    if (want_analysis) {
        FrameAnalysisParams params;
        if (out_analysis == nullptr) {
            params.analyze_debug = false;
            params.analyze_lights = false;
        }
        glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_FRAMEBUFFER_BARRIER_BIT);
        FrameAnalysis& slot = (out_analysis != nullptr) ? *out_analysis : analysis_scratch;
        slot = analyzer_.analyze(
            display_texture_, width_, height_, last_upload_bounds_,
            std::span<const LightRef>(light_refs_.data(), light_refs_.size()),
            params);
        if (out_metrics != nullptr) {
            *out_metrics = slot.image;
        }
    }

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

    // Same normalisation as NormalizeMode::Rays in update_display.
    const float scale = viewport_scale_ > 0.0f ? viewport_scale_ : 1.0f;
    const float per_ray = total_rays_ > 0 ? scale / (float)total_rays_ : 0.0f;
    const float* m = wxyz_to_rgb_matrix();
    out_rgb.resize(pixels * 3);
    for (int y = 0; y < height_; ++y) {
        // The accumulation buffer holds the image's top row last.
        const float* src = raw.data() + (size_t)(height_ - 1 - y) * (size_t)width_ * 3;
        float* dst = out_rgb.data() + (size_t)y * (size_t)width_ * 3;
        for (int x = 0; x < width_; ++x, src += 3, dst += 3)
            for (int c = 0; c < 3; ++c)
                dst[c] = (m[3 * c] * src[0] + m[3 * c + 1] * src[1] + m[3 * c + 2] * src[2]) * per_ray;
    }
}

void Renderer::read_display_rgba(std::vector<uint8_t>& out_rgba) {
    // Use glReadPixels via the display FBO — glGetTexImage returns stale data
    // on NVIDIA EGL after many additive-blend draw operations.
    rgba_buffer_.resize((size_t)width_ * height_ * 4);
    glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, display_fbo_);
    glReadPixels(0, 0, width_, height_, GL_RGBA, GL_UNSIGNED_BYTE, rgba_buffer_.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    out_rgba = rgba_buffer_;
}

FrameAnalysis Renderer::run_frame_analysis(const FrameAnalysisParams& params) {
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_FRAMEBUFFER_BARRIER_BIT);
    return analyzer_.analyze(
        display_texture_, width_, height_, last_upload_bounds_,
        std::span<const LightRef>(light_refs_.data(), light_refs_.size()),
        params);
}
