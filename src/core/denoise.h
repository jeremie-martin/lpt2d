#pragma once

// The denoiser: from the light of few rays, close to what many more would give.
//
// How noisy the light is needs no measuring: a ray brings a known amount, so a pixel's spread follows
// from its light and the number of rays. Nor does where the bodies end. A network of ten thousand
// numbers reads the light against these and steers a filter that follows edges and ramps (denoise.comp).
// What it does depends on the exposure, since it weighs light by what is seen of it.
// docs/DENOISER.md has what it gains and where it fails; tools/denoiser/ makes its numbers.

#include <GL/glew.h>

#include <array>
#include <vector>

class Denoiser {
public:
    Denoiser() = default;
    ~Denoiser();
    Denoiser(const Denoiser&) = delete;
    Denoiser& operator=(const Denoiser&) = delete;

    void shutdown();
    // Make the programs, the first time, and the images for a frame of this size. Throws if the GPU cannot.
    void hold(int width, int height);
    // Forget the images: the frame has another size.
    void release();

    // `to_light` (row by row) takes what has accumulated in `light` to linear sRGB in units of the
    // display's white, and `a_ray` is what one ray going once across a pixel brings there, in the
    // same. `bodies` has in red a whole number for the bodies a pixel is in. Gives an image in those units.
    GLuint run(GLuint light, GLuint bodies, const std::array<float, 9>& to_light, float a_ray, int width, int height);

private:
    struct Image {
        GLuint texture = 0;
        int width = 0, height = 0;
    };
    struct Layer {
        GLuint program = 0, weights = 0;
        int from = 0, beside = -1, to = 0; // images_
        int planes = 0;                    // of four channels
    };
    bool init();

    GLuint prepare_ = 0, pass_ = 0, prepare_weights_ = 0;
    GLint loc_to_light_ = -1, loc_a_ray_ = -1, loc_pass_ = -1, loc_taps_ = -1;
    std::vector<Layer> layers_;
    std::vector<int> levels_;   // of halving at which each image is
    std::vector<Image> images_; // what the layers make, the first by the preparation, the last the answer
    GLuint light_[2] = {0, 0}, noise_ = 0;
    int width_ = 0, height_ = 0;
};
