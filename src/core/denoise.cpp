#include "denoise.h"

#include "gl_shader_utils.h"
#include "shaders.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {

// The network (tools/denoiser/export.py): planes of four channels at each size, from a quarter of the
// image down by halves, the weights of every layer in the order they are applied, as half floats, and
// of each pass of the filter the weights of a corner tap and of one on a side.
#include "denoise_weights.inc"

constexpr int kLevels = std::size(kPlanes);
constexpr int kPasses = std::size(kTaps);
constexpr int kMultiple = 4 << (kLevels - 1); // the padded image is as many pixels wide and high

float from_half(uint16_t h) {
    const int exponent = h >> 10 & 31, mantissa = h & 1023;
    const float size = exponent ? std::ldexp(1.0f + (float)mantissa / 1024.0f, exponent - 15) : std::ldexp((float)mantissa, -24);
    return h >> 15 ? -size : size;
}

GLuint program(const std::string& defines, const char* label) {
    return build_gl_program({{GL_COMPUTE_SHADER, "#version 430 core\n" + defines + denoise_comp}}, label);
}

void sample(GLint linear, GLint wrap, GLenum target) {
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, linear);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, linear);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, wrap);
}

} // namespace

Denoiser::~Denoiser() { shutdown(); }

bool Denoiser::init() {
    const uint16_t* next = kWeights;
    const auto fill = [&](GLuint& buffer, size_t numbers) {
        if ((size_t)(std::end(kWeights) - next) < numbers) throw std::logic_error("Denoiser: the weights are of another network");
        std::vector<float> values(numbers);
        for (float& v : values) v = from_half(*next++);
        clear_gl_errors(); // making programs clears them too, so each buffer is checked by itself
        glGenBuffers(1, &buffer);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
        glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(numbers * sizeof(float)), values.data(), GL_STATIC_DRAW);
        check_gl("Denoiser: the GPU cannot hold its weights");
    };
    // format() writes a decimal point whatever the locale; to_string() would write a French comma.
    prepare_ = program(std::format("#define PREPARE\n#define OUT {}\n#define OWN_NOISE {:f}\n", kPlanes[0], kOwnNoise), "denoise prepare");
    fill(prepare_weights_, 4 * kPlanes[0] + 16 * kPlanes[0] * (16 * 2 + 1));
    pass_ = program("#define PASS\n", "denoise pass");
    loc_to_light_ = glGetUniformLocation(prepare_, "uToLight");
    loc_a_ray_ = glGetUniformLocation(prepare_, "uARay");
    loc_pass_ = glGetUniformLocation(pass_, "uPass");
    loc_taps_ = glGetUniformLocation(pass_, "uTaps");

    // An image that a layer makes; its size is filled in by hold().
    images_ = {{}};
    levels_ = {0};
    const auto add = [&](const std::string& kind, int side, int stride, int from, int beside, int planes, int at) {
        const int in = kPlanes[levels_[from]];
        Layer& layer = layers_.emplace_back();
        layer.program = program("#define LAYER\n" + kind + "#define SIDE " + std::to_string(side) + "\n#define STRIDE " + std::to_string(stride) +
                                "\n#define IN " + std::to_string(in) + "\n#define OUT " + std::to_string(planes) + "\n", "denoise layer");
        fill(layer.weights, (size_t)(4 * planes + 16 * planes * in * side * side));
        layer.from = from;
        layer.beside = beside;
        layer.to = (int)images_.size();
        layer.planes = planes;
        images_.emplace_back();
        levels_.push_back(at);
        return layer.to;
    };
    int down[kLevels], now = 0;
    for (int i = 0; i < kLevels; ++i) {
        if (i > 0) now = add("", 3, 2, now, -1, kPlanes[i], i);
        down[i] = now = add("#define RESIDUAL\n", 3, 1, now, -1, kPlanes[i], i);
    }
    for (int i = kLevels - 2; i >= 0; --i) {
        now = add("#define UPWARD\n", 1, 1, now, down[i], kPlanes[i], i);
        now = add("#define RESIDUAL\n", 3, 1, now, -1, kPlanes[i], i);
    }
    add("#define ANSWER\n", 1, 1, now, -1, kPasses, 0);
    if (next != std::end(kWeights)) throw std::logic_error("Denoiser: the weights are of another network");
    if (!prepare_ || !pass_) return false;
    for (const Layer& layer : layers_)
        if (!layer.program) return false;
    return true;
}

void Denoiser::release() {
    for (Image& image : images_)
        if (image.texture) glDeleteTextures(1, &image.texture), image.texture = 0;
    glDeleteTextures(2, light_);
    if (noise_) glDeleteTextures(1, &noise_);
    light_[0] = light_[1] = noise_ = 0;
    width_ = height_ = 0;
}

void Denoiser::shutdown() {
    release();
    for (const Layer& layer : layers_) {
        if (layer.program) glDeleteProgram(layer.program);
        glDeleteBuffers(1, &layer.weights);
    }
    layers_.clear();
    images_.clear();
    if (prepare_) glDeleteProgram(prepare_);
    if (pass_) glDeleteProgram(pass_);
    if (prepare_weights_) glDeleteBuffers(1, &prepare_weights_);
    prepare_ = pass_ = prepare_weights_ = 0;
}

void Denoiser::hold(int width, int height) {
    if (width == width_ && height == height_) return;
    release();
    const int across = (width + kMultiple - 1) / kMultiple * kMultiple / 4, down = (height + kMultiple - 1) / kMultiple * kMultiple / 4;
    const auto plane = [](GLuint& texture, GLenum format, int w, int h) {
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
        sample(GL_LINEAR, GL_CLAMP_TO_EDGE, GL_TEXTURE_2D);
    };
    try {
        if (!prepare_ && !init()) throw std::runtime_error("Denoiser: its programs could not be made");
        clear_gl_errors();
        for (GLuint& light : light_) plane(light, GL_RGBA16F, width, height);
        plane(noise_, GL_RGBA16F, across, down);
        for (size_t i = 0; i < images_.size(); ++i) {
            Image& image = images_[i];
            const bool answer = i + 1 == images_.size();
            image.width = across >> levels_[i];
            image.height = down >> levels_[i];
            glGenTextures(1, &image.texture);
            glBindTexture(GL_TEXTURE_2D_ARRAY, image.texture);
            glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA16F, image.width, image.height, answer ? kPasses : kPlanes[levels_[i]]);
            sample(answer ? GL_LINEAR : GL_NEAREST, answer ? GL_CLAMP_TO_EDGE : GL_CLAMP_TO_BORDER, GL_TEXTURE_2D_ARRAY);
        }
        check_gl("Denoiser: the GPU cannot hold its images");
    } catch (...) {
        shutdown(); // the next to ask begins anew, and what was held of it until now is free
        throw;
    }
    width_ = width;
    height_ = height;
}

GLuint Denoiser::run(GLuint light, GLuint bodies, const std::array<float, 9>& to_light, float a_ray, int width, int height) {
    hold(width, height);
    clear_gl_errors();
    const auto read = [](int unit, GLenum target, GLuint texture) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(target, texture);
    };
    const auto write = [](int unit, GLuint texture, GLenum format, bool layers) {
        glBindImageTexture(unit, texture, 0, layers, 0, GL_WRITE_ONLY, format);
    };
    const auto dispatch = [](int w, int h, int x, int y, int planes) {
        glDispatchCompute((w + x - 1) / x, (h + y - 1) / y, planes);
        // What one program wrote, the next reads, or writes over; the last one's may be read back.
        glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    };

    glUseProgram(prepare_);
    glUniformMatrix3fv(loc_to_light_, 1, GL_TRUE, to_light.data());
    glUniform1f(loc_a_ray_, a_ray);
    read(0, GL_TEXTURE_2D, light);
    read(1, GL_TEXTURE_2D, bodies);
    write(0, light_[0], GL_RGBA16F, false);
    write(1, noise_, GL_RGBA16F, false);
    write(2, images_[0].texture, GL_RGBA16F, true);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, prepare_weights_);
    dispatch(images_[0].width, images_[0].height, 8, 4, 1);

    read(2, GL_TEXTURE_2D, noise_);
    for (const Layer& layer : layers_) {
        const Image& to = images_[layer.to];
        glUseProgram(layer.program);
        read(0, GL_TEXTURE_2D_ARRAY, images_[layer.from].texture);
        if (layer.beside >= 0) read(1, GL_TEXTURE_2D_ARRAY, images_[layer.beside].texture);
        write(0, to.texture, GL_RGBA16F, true);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, layer.weights);
        dispatch(to.width, to.height, 32, 8, layer.planes); // each thread has four pixels
    }

    glUseProgram(pass_);
    read(1, GL_TEXTURE_2D_ARRAY, images_.back().texture);
    for (int pass = 0; pass < kPasses; ++pass) {
        glUniform1i(loc_pass_, pass);
        glUniform2fv(loc_taps_, 1, kTaps[pass]);
        read(0, GL_TEXTURE_2D, light_[pass % 2]);
        write(0, light_[1 - pass % 2], GL_RGBA16F, false);
        dispatch(width, height, 16, 8, 1);
    }
    glUseProgram(0);
    glActiveTexture(GL_TEXTURE0);
    check_gl("Denoiser: the GPU did not denoise");
    return light_[kPasses % 2];
}
