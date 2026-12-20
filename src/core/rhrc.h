#pragma once
//
// Reciprocal Holographic Radiance Cascades (R-HRC) on the GPU.
//
// Solves 2D fluence on an N x N pixel grid from per-pixel emission and
// opacity, in O(N^2 log N) regardless of how many emitters or occluders the
// grid holds. It models emission, occlusion and absorbing media only: there
// are no surfaces, so no reflection or refraction.
//
// References:
// - A. Sannikov, "Radiance Cascades" (2023), the cascade idea.
// - R. Freeman, A. Sannikov, A. Margel, "Holographic Radiance Cascades for 2D
//   Global Illumination" (arXiv:2505.02041), which builds long rays by merging
//   pairs of half-length rays.
// - O. Reed, "Reciprocal HRC" (2026, orionreed.github.io/radiance/reciprocal-hrc),
//   which defines a pairwise energy over the merged rays and obtains the
//   fluence as its gradient, so the downward pass is the transpose of the merge.
//
// Requires a current GL 4.3 context with GLEW initialised.

#include <GL/glew.h>

#include <vector>

class RhrcSolver {
public:
    RhrcSolver() = default;
    ~RhrcSolver();
    RhrcSolver(const RhrcSolver&) = delete;
    RhrcSolver& operator=(const RhrcSolver&) = delete;

    // `n` must be a power of two, at least 4. `float32` stores rays and
    // adjoints as 32-bit floats instead of 16-bit: twice the memory.
    bool init(int n, bool float32 = false);
    void shutdown();

    // n * n RGBA floats, row-major: rgb emission, a opacity in [0, 1].
    void upload(const float* rgba);
    // Runs every pass. Does not wait for the GPU.
    void solve();
    // n * n RGBA floats: rgb fluence. Waits for the GPU.
    void read(float* rgba) const;

    GLuint fluence_texture() const { return fluence_; }
    int size() const { return n_; }
    // Bytes of texture memory held.
    long long bytes() const { return bytes_; }

private:
    GLuint make_texture(int width, int height, GLenum format);
    void dispatch(int width, int height) const;

    int n_ = 0;
    long long bytes_ = 0;
    GLenum format_ = GL_RGBA16F;
    GLuint up_ = 0, down_ = 0, pixels_ = 0;
    GLuint scene_ = 0, fluence_ = 0;
    std::vector<GLuint> kept_; // by log2(level); levels 2 .. n/2
    GLuint other_[2] = {0, 0};
    GLuint adj_f_[2] = {0, 0};
    GLuint adj_b_[2] = {0, 0};
};
