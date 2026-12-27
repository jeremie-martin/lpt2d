#pragma once

// The glow of a look: what is brighter than white, spread by gaussians. Their sizes are shares of
// the height of the shot's frame, so a glow is as large at any image size and in any view of it.
//
// Each gaussian is held on a grid of its own, about two texels to its size, so all of them
// together cost a fixed number of samples per pixel of the frame's height. Each is made from the
// one before: a gaussian of a gaussian is a gaussian, whose variance is the sum. What the display
// stage's interpolation of the grid adds is part of that sum. Sizes under a pixel come out as
// about a pixel.

#include <GL/glew.h>

#include <array>

struct Look;

class Glow {
public:
    static constexpr int kCount = 5;

    Glow() = default;
    ~Glow();
    Glow(const Glow&) = delete;
    Glow& operator=(const Glow&) = delete;

    bool init();
    void shutdown();
    // Forget the images: the frame has another size.
    void release();

    // How much of each gaussian a look adds; all 0 when it has no glow.
    static std::array<float, kCount> weights(const Look& look);

    // Draw into an image of that size what is to spread; what is bound is then the caller's to draw to.
    void begin(int width, int height);
    // Spread what was drawn, `frame_height` being the height of the shot's frame in pixels of it.
    void spread(float frame_height);
    // Bind the spread images to texture units `first_unit` and up.
    void bind(int first_unit) const;

private:
    struct Image {
        GLuint texture = 0;
        int width = 0, height = 0;
        void hold(int width, int height);
    };
    void blur(const Image& from, Image& to, bool across, float sigma);

    GLuint program_ = 0, vao_ = 0, fbo_ = 0;
    GLint loc_source_ = -1, loc_along_ = -1, loc_sigma_ = -1;
    Image excess_;
    std::array<Image, kCount> across_, spread_; // blurred one way, and both
};
