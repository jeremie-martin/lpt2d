#include "linespace.h"

#include "gl_shader_utils.h"
#include "shaders.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

constexpr int kMargin = 4;
// Integral of the quad pipeline's cross-section, 1 - smoothstep(0.5, 1, |d| / 1.5).
constexpr float kLineArea = 2.25f;
// Largest colour the wavelength table produces, with headroom.
constexpr float kColourBound = 8.0f;

// 5x5 kernel that widens the hierarchy's unit-width lines to the quad
// cross-section; least-squares fit, see experiments/rhrc/linespace.py.
constexpr float kK00 = 0.2655f, kK01 = 0.183625f, kK11 = 0.0f;
constexpr float kK02 = 0.0f, kK12 = 0.0f, kK22 = 0.0f;
constexpr float kKernel[25] = {
    kK22, kK12, kK02, kK12, kK22, //
    kK12, kK11, kK01, kK11, kK12, //
    kK02, kK01, kK00, kK01, kK02, //
    kK12, kK11, kK01, kK11, kK12, //
    kK22, kK12, kK02, kK12, kK22,
};

GLuint build_compute(const char* define, const char* body, const char* label) {
    std::string src = "#version 430 core\n";
    if (define) {
        src += "#define ";
        src += define;
        src += " 1\n";
    }
    src += body;
    GLuint cs = compile_gl_shader(GL_COMPUTE_SHADER, src.c_str(), label);
    return cs ? link_gl_compute(cs, label) : 0;
}

GLint loc(GLuint program, const char* name) { return glGetUniformLocation(program, name); }

GLuint make_float_texture(int width, int height) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    return tex;
}

// Rows of rays an orientation holds below level `level`, or in total.
long long lines_below(int rows, int level) {
    long long lines = 0;
    for (int l = 1; l < level; l *= 2)
        lines += static_cast<long long>(2 * l + 1) * (rows / l);
    return lines;
}

double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

LineSpace::~LineSpace() { shutdown(); }

bool LineSpace::init(int width, int height, int lmax) {
    shutdown();
    if (width < 1 || height < 1 || lmax < 2 || (lmax & (lmax - 1)) != 0) {
        std::cerr << "LineSpace: lmax must be a power of two, at least 2\n";
        return false;
    }
    profile_ = std::getenv("LPT2D_LINESPACE_PROFILE") != nullptr;
    deposit_ = build_compute(profile_ ? "COUNT" : nullptr, linespace_deposit_comp, "linespace_deposit.comp");
    level_ = build_compute("PASS_LEVEL", linespace_gather_comp, "linespace_gather.comp (level)");
    pixels_ = build_compute("PASS_PIXELS", linespace_gather_comp, "linespace_gather.comp (pixels)");
    GLuint vs = compile_gl_shader(GL_VERTEX_SHADER, postprocess_vert, "postprocess.vert");
    GLuint fs = compile_gl_shader(GL_FRAGMENT_SHADER, linespace_resolve_frag, "linespace_resolve.frag");
    resolve_ = vs && fs ? link_gl_program(vs, fs, "linespace_resolve") : 0;
    if (!deposit_ || !level_ || !pixels_ || !resolve_) {
        shutdown();
        return false;
    }

    width_ = width;
    height_ = height;
    lmax_ = lmax;
    if (const char* flush = std::getenv("LPT2D_LINESPACE_FLUSH"))
        flush_rays_ = std::max<int64_t>(1, std::atoll(flush));
    trace_ms_ = deposit_ms_ = resolve_ms_ = 0.0;
    resolves_ = 0;
    const int gw = width + 2 * kMargin, gh = height + 2 * kMargin;
    const auto whole = [lmax](int n) { return (n + lmax - 1) / lmax * lmax; };
    rows_[0] = whole(gh);
    cols_[0] = gw;
    rows_[1] = whole(gw);
    cols_[1] = gh;

    long long slots = 0;
    for (int o = 0; o < 2; o++) {
        base_[o] = static_cast<uint32_t>(slots);
        slots += lines_below(rows_[o], 2 * lmax) * cols_[o];
    }
    const long long slot_bytes = slots * 3 * static_cast<long long>(sizeof(uint32_t));
    GLint64 limit = 0;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &limit);
    if (slot_bytes > limit) {
        std::cerr << "LineSpace: " << slot_bytes << " bytes of slots exceed the GPU's buffer limit\n";
        shutdown();
        return false;
    }
    glGenBuffers(1, &slots_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, slots_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(slot_bytes), nullptr, GL_DYNAMIC_COPY);
    glGenBuffers(1, &stats_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, stats_);
    const uint32_t zero[4] = {0, 0, 0, 0};
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(zero), zero, GL_DYNAMIC_COPY);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    if (glGetError() != GL_NO_ERROR) {
        std::cerr << "LineSpace: could not allocate " << slot_bytes << " bytes of slots\n";
        shutdown();
        return false;
    }
    clear_slots();

    const int level_w = std::max(cols_[0], cols_[1]), level_h = 3 * std::max(rows_[0], rows_[1]);
    for (GLuint& tex : levels_)
        tex = make_float_texture(level_w, level_h);
    image_ = make_float_texture(gw, gh);
    glGenVertexArrays(1, &vao_);
    bytes_ = slot_bytes + 16LL * (2LL * level_w * level_h + static_cast<long long>(gw) * gh);
    return true;
}

void LineSpace::shutdown() {
    if (profile_ && resolves_ > 0) {
        uint32_t st[4] = {0, 0, 0, 0};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, stats_);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(st), st);
        std::cerr << "LineSpace: " << st[1] << " segments, " << st[2] << " puts\n";
        std::cerr << "LineSpace: trace " << trace_ms_ << " ms, deposit " << deposit_ms_ << " ms, resolve "
                  << resolve_ms_ << " ms in " << resolves_ << " resolves, " << overflows() << " overflows, "
                  << bytes_ / (1024 * 1024) << " MB\n";
    }
    profile_ = false;
    for (GLuint p : {deposit_, level_, pixels_, resolve_})
        if (p)
            glDeleteProgram(p);
    for (GLuint b : {slots_, stats_})
        if (b)
            glDeleteBuffers(1, &b);
    for (GLuint t : {levels_[0], levels_[1], image_})
        if (t)
            glDeleteTextures(1, &t);
    if (vao_)
        glDeleteVertexArrays(1, &vao_);
    deposit_ = level_ = pixels_ = resolve_ = slots_ = stats_ = levels_[0] = levels_[1] = image_ = vao_ = 0;
    pending_rays_ = 0;
    bytes_ = 0;
}

void LineSpace::clear_slots() {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, slots_);
    glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

void LineSpace::discard() {
    if (pending_rays_ > 0)
        clear_slots();
    pending_rays_ = 0;
}

uint32_t LineSpace::overflows() const {
    uint32_t count = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, stats_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(count), &count);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    return count;
}

bool LineSpace::must_resolve_before(int64_t rays, float intensity) const {
    return pending_rays_ > 0 && (pending_rays_ + rays > flush_rays_ || intensity != intensity_);
}

void LineSpace::deposit(GLuint segments, GLuint draw_cmd, size_t capacity, const View& view, float intensity,
                        int64_t rays) {
    if (pending_rays_ == 0) {
        // Even if every ray of a flush landed in one slot at full brightness, it would not wrap.
        intensity_ = intensity;
        const double worst = static_cast<double>(std::max(rays, flush_rays_)) * kColourBound * kLineArea * 1.4143 *
                             std::max(intensity, 1e-6f);
        scale_ = static_cast<float>(4294967295.0 / worst);
    }
    pending_rays_ += rays;

    double t0 = 0.0;
    if (profile_) {
        t0 = now_ms();
        glFinish(); // the trace that produced these segments
        trace_ms_ += now_ms() - t0;
        t0 = now_ms();
    }
    glUseProgram(deposit_);
    glUniform2f(loc(deposit_, "uResolution"), static_cast<float>(width_), static_cast<float>(height_));
    glUniform2f(loc(deposit_, "uBoundsMin"), view.bounds_min_x, view.bounds_min_y);
    glUniform2f(loc(deposit_, "uViewScale"), view.scale, view.scale);
    glUniform2f(loc(deposit_, "uViewOffset"), view.offset_x, view.offset_y);
    glUniform1f(loc(deposit_, "uMargin"), static_cast<float>(kMargin));
    glUniform1i(loc(deposit_, "uLmax"), lmax_);
    glUniform2i(loc(deposit_, "uRows"), rows_[0], rows_[1]);
    glUniform2i(loc(deposit_, "uCols"), cols_[0], cols_[1]);
    glUniform1uiv(loc(deposit_, "uBase"), 2, base_);
    glUniform1f(loc(deposit_, "uScale"), scale_);
    glUniform1f(loc(deposit_, "uLineArea"), kLineArea);
    glUniform1ui(loc(deposit_, "uSeed"), seed_++ * 0x9E3779B9u);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, segments);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, draw_cmd);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, slots_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, stats_);
    glDispatchCompute(static_cast<GLuint>((capacity + 63) / 64), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, 0);
    glUseProgram(0);
    if (profile_) {
        glFinish();
        deposit_ms_ += now_ms() - t0;
    }
}

void LineSpace::resolve(GLuint target_fbo) {
    if (pending_rays_ == 0)
        return;
    const auto groups = [](int n) { return static_cast<GLuint>((n + 7) / 8); };
    const double t0 = profile_ ? now_ms() : 0.0;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, slots_);
    glActiveTexture(GL_TEXTURE0);

    for (int o = 0; o < 2; o++) {
        const int rows = rows_[o], cols = cols_[o];
        int src = 0;
        glUseProgram(level_);
        glUniform1i(loc(level_, "uRows"), rows);
        glUniform1i(loc(level_, "uCols"), cols);
        glUniform1ui(loc(level_, "uBase"), base_[o]);
        glUniform1i(loc(level_, "uParent"), 0);
        for (int c = lmax_ / 2; c >= 1; c /= 2) {
            const int dst = 1 - src;
            glUniform1i(loc(level_, "uLevel"), c);
            glUniform1i(loc(level_, "uTop"), c == lmax_ / 2);
            glBindTexture(GL_TEXTURE_2D, levels_[src]);
            glBindImageTexture(0, levels_[dst], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
            glDispatchCompute(groups(cols), groups((2 * c + 1) * (rows / c)), 1);
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
            src = dst;
        }

        glUseProgram(pixels_);
        glUniform1i(loc(pixels_, "uRows"), rows);
        glUniform1i(loc(pixels_, "uCols"), cols);
        glUniform1ui(loc(pixels_, "uBase"), base_[o]);
        glUniform1i(loc(pixels_, "uParent"), 0);
        glUniform1i(loc(pixels_, "uOrient"), o);
        glBindTexture(GL_TEXTURE_2D, levels_[src]);
        glBindImageTexture(0, image_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
        glDispatchCompute(groups(cols), groups(rows), 1);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    glViewport(0, 0, width_, height_);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glUseProgram(resolve_);
    glBindTexture(GL_TEXTURE_2D, image_);
    glUniform1i(loc(resolve_, "uImage"), 0);
    glUniform1i(loc(resolve_, "uMargin"), kMargin);
    glUniform1f(loc(resolve_, "uInvScale"), 1.0f / scale_);
    glUniform1fv(loc(resolve_, "uKernel"), 25, kKernel);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);

    clear_slots();
    pending_rays_ = 0;
    if (profile_) {
        glFinish();
        resolve_ms_ += now_ms() - t0;
        resolves_++;
    }
}
