#include "rhrc.h"

#include "gl_shader_utils.h"
#include "shaders.h"

#include <iostream>
#include <string>

namespace {

GLuint build_pass(const char* define, const char* label) {
    std::string src = "#version 430 core\n#define ";
    src += define;
    src += " 1\n";
    src += rhrc_comp;
    GLuint cs = compile_gl_shader(GL_COMPUTE_SHADER, src.c_str(), label);
    return cs ? link_gl_compute(cs, label) : 0;
}

void bind_sampler(GLuint program, const char* name, int unit, GLuint texture) {
    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
    glBindTexture(GL_TEXTURE_2D, texture);
    glUniform1i(glGetUniformLocation(program, name), unit);
}

void set_int(GLuint program, const char* name, int value) {
    glUniform1i(glGetUniformLocation(program, name), value);
}

int level_rows(int n, int level) { return (2 * level + 1) * (n / level); }

size_t log2i(int level) {
    size_t log = 0;
    while ((1 << log) < level)
        log++;
    return log;
}

} // namespace

RhrcSolver::~RhrcSolver() { shutdown(); }

GLuint RhrcSolver::make_texture(int width, int height, GLenum format) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    bytes_ += static_cast<long long>(width) * height * (format == GL_RGBA16F ? 8 : 16);
    return tex;
}

bool RhrcSolver::init(int n, bool float32) {
    shutdown();
    if (n < 4 || (n & (n - 1)) != 0) {
        std::cerr << "RhrcSolver: size must be a power of two, at least 4\n";
        return false;
    }
    up_ = build_pass("PASS_UP", "rhrc.comp (up)");
    down_ = build_pass("PASS_DOWN", "rhrc.comp (down)");
    pixels_ = build_pass("PASS_PIXELS", "rhrc.comp (pixels)");
    if (!up_ || !down_ || !pixels_) {
        shutdown();
        return false;
    }

    n_ = n;
    format_ = float32 ? GL_RGBA32F : GL_RGBA16F;
    const GLenum format = format_;
    const int width = n + 1;
    scene_ = make_texture(n, n, GL_RGBA32F);
    fluence_ = make_texture(n, n, GL_RGBA32F);
    kept_.assign(1, 0); // no texture for level 1: its rays are read from the scene
    for (int level = 2; level < n; level *= 2)
        kept_.push_back(make_texture(width, level_rows(n, level), format));
    for (int k = 0; k < 2; k++) {
        other_[k] = make_texture(width, level_rows(n, 2), format);
        adj_f_[k] = make_texture(width, level_rows(n, 1), format);
        adj_b_[k] = make_texture(width, level_rows(n, 1), format);
    }
    return true;
}

void RhrcSolver::shutdown() {
    for (GLuint p : {up_, down_, pixels_})
        if (p)
            glDeleteProgram(p);
    for (GLuint t : {scene_, fluence_, other_[0], other_[1], adj_f_[0], adj_f_[1], adj_b_[0], adj_b_[1]})
        if (t)
            glDeleteTextures(1, &t);
    for (GLuint t : kept_)
        if (t)
            glDeleteTextures(1, &t);
    kept_.clear();
    up_ = down_ = pixels_ = scene_ = fluence_ = 0;
    other_[0] = other_[1] = adj_f_[0] = adj_f_[1] = adj_b_[0] = adj_b_[1] = 0;
    n_ = 0;
    bytes_ = 0;
}

void RhrcSolver::upload(const float* rgba) {
    glBindTexture(GL_TEXTURE_2D, scene_);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, n_, n_, GL_RGBA, GL_FLOAT, rgba);
}

void RhrcSolver::read(float* rgba) const {
    glBindTexture(GL_TEXTURE_2D, fluence_);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, rgba);
}

void RhrcSolver::dispatch(int width, int height) const {
    glDispatchCompute(static_cast<GLuint>((width + 7) / 8), static_cast<GLuint>((height + 7) / 8), 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
}

void RhrcSolver::solve() {
    const int n = n_, width = n + 1;
    const GLenum format = format_;
    for (int orient = 0; orient < 2; orient++) {
        // Up: build rays of level 2 .. n/2 from pairs of the level below.
        glUseProgram(up_);
        bind_sampler(up_, "uScene", 0, scene_);
        set_int(up_, "uN", n);
        set_int(up_, "uOrient", orient);
        for (int level = 2; level < n; level *= 2) {
            const size_t log = log2i(level);
            set_int(up_, "uLevel", level);
            if (level > 2) {
                bind_sampler(up_, "uKept", 1, kept_[log - 1]);
                bind_sampler(up_, "uOther", 2, other_[(log - 1) & 1]);
            }
            glBindImageTexture(0, kept_[log], 0, GL_FALSE, 0, GL_WRITE_ONLY, format);
            glBindImageTexture(1, other_[log & 1], 0, GL_FALSE, 0, GL_WRITE_ONLY, format);
            dispatch(width, level_rows(n, level));
        }

        // Down: adjoints of level n/2 .. 1, each from its parent's.
        glUseProgram(down_);
        bind_sampler(down_, "uScene", 0, scene_);
        set_int(down_, "uN", n);
        set_int(down_, "uOrient", orient);
        int src = 0;
        for (int level = n / 2; level >= 1; level /= 2) {
            const int dst = 1 - src;
            set_int(down_, "uLevel", level);
            set_int(down_, "uTop", level == n / 2);
            if (level > 1)
                bind_sampler(down_, "uKept", 1, kept_[log2i(level)]);
            bind_sampler(down_, "uAdjF", 2, adj_f_[src]);
            bind_sampler(down_, "uAdjB", 3, adj_b_[src]);
            glBindImageTexture(0, adj_f_[dst], 0, GL_FALSE, 0, GL_WRITE_ONLY, format);
            glBindImageTexture(1, adj_b_[dst], 0, GL_FALSE, 0, GL_WRITE_ONLY, format);
            dispatch(width, level_rows(n, level));
            src = dst;
        }

        glUseProgram(pixels_);
        bind_sampler(pixels_, "uScene", 0, scene_);
        bind_sampler(pixels_, "uAdjF", 2, adj_f_[src]);
        bind_sampler(pixels_, "uAdjB", 3, adj_b_[src]);
        set_int(pixels_, "uN", n);
        set_int(pixels_, "uOrient", orient);
        glBindImageTexture(0, fluence_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
        dispatch(n, n);
    }
    glUseProgram(0);
}
