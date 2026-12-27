#include "glow.h"

#include "gl_shader_utils.h"
#include "scene.h"
#include "shaders.h"

#include <algorithm>
#include <cmath>

namespace {

// The gaussians: their standard deviations in heights of the frame, and their shares of the light
// that is spread close about its source and of the light that is spread wide.
struct Gaussian {
    float size, close, wide;
};
constexpr Gaussian kGaussians[Glow::kCount] = {
    {0.0056f, 0.5f, 0.0f}, {0.014f, 0.3f, 0.0f}, {0.031f, 0.2f, 0.0f}, {0.061f, 0.0f, 0.6f}, {0.153f, 0.0f, 0.4f}};
constexpr float kClose = 1.2f, kWide = 2.0f; // the whole of each, for a glow of 1

// What is held of an image `length` pixels long that is blurred by `sigma` pixels.
int texels(int length, float sigma) {
    return std::clamp((int)std::ceil((float)length / std::max(0.5f * sigma, 1.0f)), 1, length);
}

} // namespace

Glow::~Glow() { shutdown(); }

bool Glow::init() {
    const GLuint vert = compile_gl_shader(GL_VERTEX_SHADER, postprocess_vert, "postprocess.vert");
    const GLuint frag = compile_gl_shader(GL_FRAGMENT_SHADER, glow_frag, "glow.frag");
    program_ = vert && frag ? link_gl_program(vert, frag, "glow") : 0;
    if (!program_) return false;
    loc_source_ = glGetUniformLocation(program_, "uSource");
    loc_along_ = glGetUniformLocation(program_, "uAlong");
    loc_sigma_ = glGetUniformLocation(program_, "uSigma");
    glGenVertexArrays(1, &vao_);
    glGenFramebuffers(1, &fbo_);
    return true;
}

void Glow::release() {
    const auto drop = [](Image& image) {
        if (image.texture) glDeleteTextures(1, &image.texture);
        image = {};
    };
    drop(excess_);
    for (Image& image : across_) drop(image);
    for (Image& image : spread_) drop(image);
}

void Glow::shutdown() {
    release();
    if (program_) glDeleteProgram(program_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (fbo_) glDeleteFramebuffers(1, &fbo_);
    program_ = vao_ = fbo_ = 0;
}

std::array<float, Glow::kCount> Glow::weights(const Look& look) {
    std::array<float, kCount> out;
    for (int i = 0; i < kCount; ++i)
        out[i] = look.glow * ((1.0f - look.glow_spread) * kClose * kGaussians[i].close + look.glow_spread * kWide * kGaussians[i].wide);
    return out;
}

void Glow::Image::hold(int w, int h) {
    if (texture && width == w && height == h) return;
    if (!texture) glGenTextures(1, &texture);
    width = w;
    height = h;
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_MIRRORED_REPEAT);
}

void Glow::begin(int width, int height) {
    glActiveTexture(GL_TEXTURE0);
    excess_.hold(width, height);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, excess_.texture, 0);
    glViewport(0, 0, width, height);
}

void Glow::blur(const Image& from, Image& to, bool across, float sigma) {
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, to.texture, 0);
    glViewport(0, 0, to.width, to.height);
    glBindTexture(GL_TEXTURE_2D, from.texture);
    glUniform2f(loc_along_, across ? 1.0f : 0.0f, across ? 0.0f : 1.0f);
    // The narrowest still falls on a texel; the widest leaves nothing of a mirrored image but its mean.
    glUniform1f(loc_sigma_, std::clamp(sigma, 0.2f, 2.0f * (float)(across ? from.width : from.height)));
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

void Glow::spread(float frame_height) {
    const int width = excess_.width, height = excess_.height;
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glUseProgram(program_);
    glUniform1i(loc_source_, 0);
    glBindVertexArray(vao_);
    const Image* from = &excess_;
    float blurred_x = 0.0f, blurred_y = 0.0f; // the variance `from` has, in pixels of the image
    for (int i = 0; i < kCount; ++i) {
        const float sigma = kGaussians[i].size * frame_height;
        across_[i].hold(texels(width, sigma), from->height);
        spread_[i].hold(across_[i].width, texels(height, sigma));
        // The interpolation of a grid `step` pixels apart (a cubic B-spline) has a variance of step^2 / 3.
        const auto wanted = [&](int length, int count, float blurred) {
            const float step = (float)length / (float)count;
            return std::max(sigma * sigma - step * step / 3.0f, blurred);
        };
        const float x = wanted(width, spread_[i].width, blurred_x), y = wanted(height, spread_[i].height, blurred_y);
        blur(*from, across_[i], true, std::sqrt(x - blurred_x) * (float)from->width / (float)width);
        blur(across_[i], spread_[i], false, std::sqrt(y - blurred_y) * (float)from->height / (float)height);
        blurred_x = x;
        blurred_y = y;
        from = &spread_[i];
    }
    glBindVertexArray(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Glow::bind(int first_unit) const {
    for (int i = 0; i < kCount; ++i) {
        glActiveTexture(GL_TEXTURE0 + first_unit + i);
        glBindTexture(GL_TEXTURE_2D, spread_[i].texture);
    }
}
