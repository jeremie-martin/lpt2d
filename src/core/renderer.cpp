#include "renderer.h"

#include <cstdlib>

#include "geometry.h"
#include "gl_shader_utils.h"
#include "scene.h"
#include "shaders.h"
#include "spectrum.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <iterator>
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

static uint32_t mix_seed_component(uint32_t value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

static uint32_t trace_dispatch_seed(const TraceConfig& cfg, uint32_t batch_counter) {
    uint32_t seed = batch_counter * 1000003u + 42u;
    if (cfg.seed_mode == SeedMode::Deterministic)
        return seed;

    uint32_t frame_salt = mix_seed_component(static_cast<uint32_t>(cfg.frame) + 0x9e3779b9u);
    return seed ^ frame_salt;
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
    float ior, roughness, metallic, transmission;
    float absorption, cauchy_b, albedo;
    float emission;
    float spectral_c0, spectral_c1, spectral_c2;
    float radius_sq;
    float inv_radius;
};
static_assert(sizeof(GPUCircle) == 64);

struct GPUSegment {
    float a[2];
    float b[2];
    float normal_a[2];
    float normal_b[2];
    float ior, roughness, metallic, transmission;
    float absorption, cauchy_b, albedo;
    float emission;
    float spectral_c0, spectral_c1, spectral_c2;
    float inv_len;
};
static_assert(sizeof(GPUSegment) == 80);

struct GPULight {
    uint32_t type;    // 0=point, 1=segment, 2=projector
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
};
static_assert(sizeof(GPULight) == 72);

struct GPUArc {
    float center[2];
    float radius;
    float angle_start;
    float sweep;
    float radius_sq;
    float ior, roughness, metallic, transmission;
    float absorption, cauchy_b, albedo;
    float emission;
    float spectral_c0, spectral_c1, spectral_c2;
    float inv_radius;
};
static_assert(sizeof(GPUArc) == 72);

struct GPUBezier {
    float p0[2];
    float p1[2]; // control point
    float p2[2];
    float ior, roughness, metallic, transmission;
    float absorption, cauchy_b, albedo;
    float emission;
    float spectral_c0, spectral_c1, spectral_c2;
    float _pad;
};
static_assert(sizeof(GPUBezier) == 72);

struct GPUEllipse {
    float center[2];
    float inv_a2, inv_b2;
    float rot_cos;
    float rot_sin;
    float ior, roughness, metallic, transmission;
    float absorption, cauchy_b, albedo, emission;
    float spectral_c0, spectral_c1, spectral_c2;
    float _pad1;
};
static_assert(sizeof(GPUEllipse) == 72);

struct GPUMaterial {
    float ior, roughness, metallic, transmission;
    float absorption, cauchy_b, albedo, emission;
    float spectral_c0, spectral_c1, spectral_c2;
    float _pad;
};
static_assert(sizeof(GPUMaterial) == 48);

// ─── Renderer implementation ─────────────────────────────────────────

Renderer::~Renderer() { shutdown(); }

bool Renderer::init(int width, int height, bool half_float) {
    width_ = width;
    height_ = height;
    half_precision_ = half_float;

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
    del_buf(arc_ssbo_);
    del_buf(bezier_ssbo_);
    del_buf(ellipse_ssbo_);
    del_buf(material_ssbo_);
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

    trace_loc_num_circles_ = glGetUniformLocation(trace_program_, "uNumCircles");
    trace_loc_num_segments_ = glGetUniformLocation(trace_program_, "uNumSegments");
    trace_loc_num_arcs_ = glGetUniformLocation(trace_program_, "uNumArcs");
    trace_loc_num_beziers_ = glGetUniformLocation(trace_program_, "uNumBeziers");
    trace_loc_num_ellipses_ = glGetUniformLocation(trace_program_, "uNumEllipses");
    trace_loc_num_lights_ = glGetUniformLocation(trace_program_, "uNumLights");
    trace_loc_depth_ = glGetUniformLocation(trace_program_, "uMaxDepth");
    trace_loc_seed_ = glGetUniformLocation(trace_program_, "uSeed");
    trace_loc_intensity_ = glGetUniformLocation(trace_program_, "uIntensity");
    trace_loc_batch_rays_ = glGetUniformLocation(trace_program_, "uBatchRays");
    trace_loc_num_dispatches_ = glGetUniformLocation(trace_program_, "uNumDispatches");
    trace_loc_dispatch_seeds_ = glGetUniformLocation(trace_program_, "uDispatchSeeds[0]");
    trace_loc_max_segments_ = glGetUniformLocation(trace_program_, "uMaxSegments");
    trace_loc_wavelength_lut_ = glGetUniformLocation(trace_program_, "uWavelengthLUT");
    trace_loc_material_offsets_ = glGetUniformLocation(trace_program_, "uMaterialOffsets");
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
    // Build 401-entry RGB LUT [380..780nm]
    std::vector<float> lut(401 * 3);
    for (int i = 0; i <= 400; ++i) {
        Vec3 rgb = wavelength_to_rgb(380.0f + i);
        lut[i * 3 + 0] = rgb.r;
        lut[i * 3 + 1] = rgb.g;
        lut[i * 3 + 2] = rgb.b;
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
    // Flatten scene shapes into GPU arrays
    std::vector<GPUCircle> circles;
    std::vector<GPUSegment> segs;
    std::vector<GPUArc> gpu_arcs;
    std::vector<GPUBezier> gpu_beziers;
    std::vector<GPUEllipse> gpu_ellipses;

    auto fill_material = [](auto& gpu, const Material& mat) {
        gpu.ior = mat.ior;
        gpu.roughness = mat.roughness;
        gpu.metallic = mat.metallic;
        gpu.transmission = mat.transmission;
        gpu.absorption = mat.absorption;
        gpu.cauchy_b = mat.cauchy_b;
        gpu.albedo = mat.albedo;
        gpu.emission = mat.emission;
        gpu.spectral_c0 = mat.spectral_c0;
        gpu.spectral_c1 = mat.spectral_c1;
        gpu.spectral_c2 = mat.spectral_c2;
    };

    auto set_segment_geometry = [](GPUSegment& gs, Vec2 a, Vec2 b, Vec2 normal_a, Vec2 normal_b) {
        gs.a[0] = a.x;
        gs.a[1] = a.y;
        gs.b[0] = b.x;
        gs.b[1] = b.y;
        gs.normal_a[0] = normal_a.x;
        gs.normal_a[1] = normal_a.y;
        gs.normal_b[0] = normal_b.x;
        gs.normal_b[1] = normal_b.y;
        Vec2 d = b - a;
        float len_sq = d.length_sq();
        gs.inv_len = len_sq > 0.0f ? 1.0f / std::sqrt(len_sq) : 0.0f;
    };

    // Collect all world-space shapes (ungrouped + transformed group shapes)
    std::vector<Shape> all_shapes(scene.shapes.begin(), scene.shapes.end());
    for (const auto& group : scene.groups)
        for (const auto& shape : group.shapes)
            all_shapes.push_back(transform_shape(shape, group.transform));

    for (const auto& shape : all_shapes) {
        std::visit(overloaded{
            [&](const Circle& c) {
                GPUCircle gc{};
                gc.center[0] = c.center.x;
                gc.center[1] = c.center.y;
                gc.radius = c.radius;
                gc.radius_sq = c.radius * c.radius;
                gc.inv_radius = c.radius > 0.0f ? 1.0f / c.radius : 0.0f;
                fill_material(gc, resolve_material_id(c.material_id, scene.materials));
                circles.push_back(gc);
            },
            [&](const Segment& s) {
                GPUSegment gs{};
                Vec2 d = s.b - s.a;
                Vec2 flat_normal = d.perp().normalized();
                set_segment_geometry(gs, s.a, s.b, flat_normal, flat_normal);
                fill_material(gs, resolve_material_id(s.material_id, scene.materials));
                segs.push_back(gs);
            },
            [&](const Arc& a) {
                GPUArc ga{};
                ga.center[0] = a.center.x; ga.center[1] = a.center.y;
                ga.radius = a.radius;
                ga.angle_start = a.angle_start;
                ga.sweep = a.sweep;
                ga.radius_sq = a.radius * a.radius;
                ga.inv_radius = a.radius > 0.0f ? 1.0f / a.radius : 0.0f;
                fill_material(ga, resolve_material_id(a.material_id, scene.materials));
                gpu_arcs.push_back(ga);
            },
            [&](const Bezier& b) {
                GPUBezier gb{};
                gb.p0[0] = b.p0.x; gb.p0[1] = b.p0.y;
                gb.p1[0] = b.p1.x; gb.p1[1] = b.p1.y;
                gb.p2[0] = b.p2.x; gb.p2[1] = b.p2.y;
                fill_material(gb, resolve_material_id(b.material_id, scene.materials));
                gpu_beziers.push_back(gb);
            },
            [&](const Polygon& p) {
                int n = (int)p.vertices.size();
                if (n < 2) return;
                const Material& mat = resolve_material_id(p.material_id, scene.materials);
                auto parts = decompose_rounded_polygon(p);
                for (auto& e : parts.edges) {
                    GPUSegment gs{};
                    set_segment_geometry(gs, e.a, e.b, e.normal_a, e.normal_b);
                    fill_material(gs, mat);
                    segs.push_back(gs);
                }
                for (auto& c : parts.corners) {
                    GPUArc ga{};
                    ga.center[0] = c.center.x; ga.center[1] = c.center.y;
                    ga.radius = c.radius;
                    ga.angle_start = c.angle_start;
                    ga.sweep = c.sweep;
                    ga.radius_sq = c.radius * c.radius;
                    ga.inv_radius = c.radius > 0.0f ? 1.0f / c.radius : 0.0f;
                    fill_material(ga, mat);
                    gpu_arcs.push_back(ga);
                }
            },
            [&](const Ellipse& e) {
                GPUEllipse ge{};
                ge.center[0] = e.center.x; ge.center[1] = e.center.y;
                float a2 = e.semi_a * e.semi_a;
                float b2 = e.semi_b * e.semi_b;
                ge.inv_a2 = a2 > 0.0f ? 1.0f / a2 : 0.0f;
                ge.inv_b2 = b2 > 0.0f ? 1.0f / b2 : 0.0f;
                ge.rot_cos = std::cos(e.rotation);
                ge.rot_sin = std::sin(e.rotation);
                fill_material(ge, resolve_material_id(e.material_id, scene.materials));
                gpu_ellipses.push_back(ge);
            },
            [&](const Path& path) {
                auto parts = decompose_path(path);
                const Material& mat = resolve_material_id(path.material_id, scene.materials);
                for (auto& curve : parts.curves) {
                    GPUBezier gb{};
                    gb.p0[0] = curve.p0.x; gb.p0[1] = curve.p0.y;
                    gb.p1[0] = curve.p1.x; gb.p1[1] = curve.p1.y;
                    gb.p2[0] = curve.p2.x; gb.p2[1] = curve.p2.y;
                    fill_material(gb, mat);
                    gpu_beziers.push_back(gb);
                }
            },
        }, shape);
    }

    // Collect all world-space lights (ungrouped + transformed group lights)
    std::vector<Light> all_lights(scene.lights.begin(), scene.lights.end());
    for (const auto& group : scene.groups)
        for (const auto& light : group.lights)
            all_lights.push_back(transform_light(light, group.transform));

    for (const auto& shape : all_shapes) {
        auto el = emission_light(shape, scene.materials);
        all_lights.insert(all_lights.end(), el.begin(), el.end());
    }

    std::vector<GPULight> gpu_lights;
    std::vector<float> cum_weights;
    float total = 0.0f;

    // Rebuild the LightRef cache for frame analysis. Only point lights
    // contribute circles; segment/projector lights and shape emissions don't
    // produce a single focal spot in screen space.
    light_refs_.clear();
    last_upload_bounds_ = bounds;

    for (const auto& light : all_lights) {
        GPULight gl{};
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
        gl.wavelength_min = spectrum.wavelength_min;
        gl.wavelength_max = spectrum.wavelength_max;
        gl.spectrum_type = static_cast<uint32_t>(spectrum.type);
        gl.spectral_c0 = spectrum.spectral_c0;
        gl.spectral_c1 = spectrum.spectral_c1;
        gl.spectral_c2 = spectrum.spectral_c2;
        total += gl.intensity;
        cum_weights.push_back(total);
        gpu_lights.push_back(gl);
    }

    num_circles_ = (int)circles.size();
    num_segments_ = (int)segs.size();
    num_arcs_ = (int)gpu_arcs.size();
    num_beziers_ = (int)gpu_beziers.size();
    num_ellipses_ = (int)gpu_ellipses.size();
    num_lights_ = (int)gpu_lights.size();

    // Upload SSBOs
    auto upload = [](GLuint& ssbo, const void* data, size_t bytes) {
        if (!ssbo) glGenBuffers(1, &ssbo);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
        glBufferData(GL_SHADER_STORAGE_BUFFER, std::max(bytes, (size_t)4), data, GL_STATIC_DRAW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    };

    upload(circle_ssbo_, circles.data(), circles.size() * sizeof(GPUCircle));
    upload(segment_ssbo_, segs.data(), segs.size() * sizeof(GPUSegment));
    upload(arc_ssbo_, gpu_arcs.data(), gpu_arcs.size() * sizeof(GPUArc));
    upload(bezier_ssbo_, gpu_beziers.data(), gpu_beziers.size() * sizeof(GPUBezier));
    upload(ellipse_ssbo_, gpu_ellipses.data(), gpu_ellipses.size() * sizeof(GPUEllipse));
    upload(light_ssbo_, gpu_lights.data(), gpu_lights.size() * sizeof(GPULight));
    upload(light_weights_ssbo_, cum_weights.data(), cum_weights.size() * sizeof(float));

    // Build flat material buffer (one GPUMaterial per primitive, ordered by type)
    auto extract_mat = [](const auto& prim) -> GPUMaterial {
        return {prim.ior, prim.roughness, prim.metallic, prim.transmission,
                prim.absorption, prim.cauchy_b, prim.albedo, prim.emission,
                prim.spectral_c0, prim.spectral_c1, prim.spectral_c2, 0.0f};
    };

    std::vector<GPUMaterial> flat_mats;
    uint32_t mat_offsets[5];
    mat_offsets[0] = 0; // circles
    for (auto& c : circles) flat_mats.push_back(extract_mat(c));
    mat_offsets[1] = (uint32_t)flat_mats.size(); // segments
    for (auto& s : segs) flat_mats.push_back(extract_mat(s));
    mat_offsets[2] = (uint32_t)flat_mats.size(); // arcs
    for (auto& a : gpu_arcs) flat_mats.push_back(extract_mat(a));
    mat_offsets[3] = (uint32_t)flat_mats.size(); // beziers
    for (auto& b : gpu_beziers) flat_mats.push_back(extract_mat(b));
    mat_offsets[4] = (uint32_t)flat_mats.size(); // ellipses
    for (auto& e : gpu_ellipses) flat_mats.push_back(extract_mat(e));

    upload(material_ssbo_, flat_mats.data(), flat_mats.size() * sizeof(GPUMaterial));

    update_viewport(bounds);

    glUseProgram(trace_program_);
    glUniform1ui(trace_loc_num_circles_, num_circles_);
    glUniform1ui(trace_loc_num_segments_, num_segments_);
    glUniform1ui(trace_loc_num_arcs_, num_arcs_);
    glUniform1ui(trace_loc_num_beziers_, num_beziers_);
    glUniform1ui(trace_loc_num_ellipses_, num_ellipses_);
    glUniform1ui(trace_loc_num_lights_, num_lights_);
    glUniform1uiv(trace_loc_material_offsets_, 5, mat_offsets);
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
    size_t max_segs = (size_t)cfg.batch_size * (size_t)cfg.depth * (size_t)num_dispatches;

    // Reallocate output SSBO if needed (sized for all dispatches)
    if (max_segs > max_output_segments_) {
        max_output_segments_ = max_segs;
        if (!output_ssbo_) glGenBuffers(1, &output_ssbo_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, output_ssbo_);
        // LineSeg = vec2 p0 + vec2 p1 + vec4 color = 32 bytes (must match GLSL std430)
        static constexpr size_t kLineSegBytes = 32;
        glBufferData(GL_SHADER_STORAGE_BUFFER, max_segs * kLineSegBytes, nullptr, GL_DYNAMIC_COPY);
        GLenum err = glGetError();
        if (err == GL_OUT_OF_MEMORY) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
            throw std::runtime_error("Renderer: trace output buffer allocation exceeded available GPU memory");
        }
        if (err != GL_NO_ERROR) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
            throw std::runtime_error("Renderer: trace output buffer allocation failed");
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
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

    // ── Dispatch N compute batches ──
    glUseProgram(trace_program_);
    glUniform1ui(trace_loc_batch_rays_, (GLuint)cfg.batch_size);
    glUniform1ui(trace_loc_num_dispatches_, (GLuint)num_dispatches);
    glUniform1ui(trace_loc_depth_, cfg.depth);
    glUniform1f(trace_loc_intensity_, cfg.intensity);
    glUniform1ui(trace_loc_max_segments_, max_segs);
    GLuint dispatch_seeds[16] = {};
    for (int d = 0; d < num_dispatches; ++d)
        dispatch_seeds[d] = trace_dispatch_seed(cfg, batch_counter_ + (uint32_t)d);
    glUniform1uiv(trace_loc_dispatch_seeds_, num_dispatches, dispatch_seeds);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_1D, wavelength_lut_);
    glUniform1i(trace_loc_wavelength_lut_, 0);

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, circle_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, segment_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, light_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, output_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, draw_cmd_buffer_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, light_weights_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, arc_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, bezier_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, ellipse_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, material_ssbo_);

    GLuint groups = (GLuint)(((size_t)cfg.batch_size * (size_t)num_dispatches + 63u) / 64u);
    glUniform1ui(trace_loc_seed_, dispatch_seeds[0]);
    glDispatchCompute(groups, 1, 1);
    batch_counter_ += (uint32_t)num_dispatches;
    last_trace_dispatches_ = num_dispatches;
    last_trace_rays_ = (int64_t)cfg.batch_size * num_dispatches;
    total_rays_ += last_trace_rays_;
    ++trace_generation_;

    // Final barrier before draw (need command barrier for indirect draw)
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);

    last_trace_intensity_ = cfg.intensity;
    draw_trace_output(output_ssbo_, draw_cmd_buffer_, max_segs, last_trace_rays_, cfg.intensity);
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
    const char* enabled = std::getenv("LPT2D_LINESPACE");
    if (!enabled || enabled[0] == '\0' || enabled[0] == '0')
        return;
    const char* lmax = std::getenv("LPT2D_LINESPACE_LMAX");
    auto ls = std::make_unique<LineSpace>();
    if (lmax ? ls->init(width_, height_, std::atoi(lmax)) : ls->init(width_, height_))
        linespace_ = std::move(ls);
    else
        std::cerr << "Renderer: line-space accumulation unavailable, drawing quads\n";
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
