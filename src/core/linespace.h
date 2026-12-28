#pragma once
//
// Line-space accumulation: how traced ray segments become pixels.
//
// Drawing a segment pixel by pixel costs its length, for every ray. Here each
// segment is deposited onto O(log length) rays of a hierarchy, and a gather
// pass turns the deposits into pixels at a cost that depends on the image
// size only.
//
// The hierarchy and the gather are the downward pass of Holographic Radiance
// Cascades (Freeman, Sannikov, Margel, arXiv:2505.02041) in the transposed
// form of Reciprocal HRC (O. Reed, 2026): a ray of level L spans L rows and
// ends D columns from where it starts, and hands its weight to two rays of
// level L/2. There are two hierarchies, one for lines closer to vertical and
// one for lines closer to horizontal. Tracing is untouched, so reflection,
// refraction and dispersion are exactly what the tracer computes.
//
// A segment deposits exactly its length: the rows it ends in get the share
// of them it covers. Lines come out one pixel wide. What a deposit amounts to
// once gathered, where that is exact and what is done where it is not, is in
// linespace_deposit.comp and docs/LINE_SPACE.md.
//
// Deposits are 32-bit fixed point with random rounding; the hierarchy is
// resolved every 16 million rays at the latest, and the fixed-point step is
// sized so that a slot does not overflow before then unless lights are far
// brighter than usual. Overflow is detected and reported.
//
// Requires a current GL 4.3 context with GLEW initialised.

#include <GL/glew.h>

#include <cstddef>
#include <cstdint>

// What a frame's time goes to. Measuring it means waiting for the GPU after each step, which
// costs a little; counting segments and deposits also slows the deposits themselves, so the
// times of a counted frame are not those of a render.
enum class Profiling { Off, Times, Counts };

struct RenderProfile {
    double trace_ms = 0.0, deposit_ms = 0.0, gather_ms = 0.0; // since the image was last sized
    long long segments = 0, deposits = 0;                     // with Profiling::Counts
    long long bytes = 0;                                      // of GPU memory held by line space
};

class LineSpace {
public:
    struct View {
        float bounds_min_x, bounds_min_y;
        float scale;
        float offset_x, offset_y;
    };

    LineSpace() = default;
    ~LineSpace();
    LineSpace(const LineSpace&) = delete;
    LineSpace& operator=(const LineSpace&) = delete;

    // `lmax` is the longest hierarchy ray in rows, a power of two from 2 to 128.
    // Again for another size: only what depends on it is made anew, the programs stay.
    bool init(int width, int height, Profiling profiling = Profiling::Off, int lmax = 16);
    void shutdown();

    // True when the hierarchy has to be resolved before depositing `rays`
    // more rays traced at `intensity`.
    bool must_resolve_before(int64_t rays, float intensity) const;
    // Deposit the segments the tracer wrote: `segments` holds LineSeg records
    // and `traced_count` their number.
    void deposit(GLuint segments, GLuint traced_count, size_t capacity, const View& view, float intensity, int64_t rays);
    bool pending() const { return pending_rays_ > 0; }
    // Gather everything deposited, add it to `target_fbo` and empty the
    // hierarchy.
    void resolve(GLuint target_fbo);
    void discard();

    // Slots that wrapped around since init: non-zero means lost light.
    uint32_t overflows() const;
    RenderProfile profile() const {
        return {trace_ms_, deposit_ms_, resolve_ms_, segments_counted_, puts_counted_, bytes_};
    }

private:
    bool build_programs(bool counting);
    void release(); // everything but the programs
    void clear_slots();

    int width_ = 0, height_ = 0, lmax_ = 0;
    int rows_[2] = {0, 0}, cols_[2] = {0, 0};
    long long words_[2] = {0, 0}; // 32-bit words in each orientation's slot buffer
    long long bytes_ = 0;
    int64_t pending_rays_ = 0;
    float intensity_ = 0.0f;
    float scale_ = 1.0f;
    uint32_t seed_ = 1;
    long long band_cells_ = 0; // start cells deposited in one pass, chosen for the GPU
    double headroom_ = 1.0; // grows when a slot overflows
    uint32_t overflows_seen_ = 0;
    bool profile_ = false; // Profiling::Times or Counts
    bool counting_ = false;
    double trace_ms_ = 0.0, deposit_ms_ = 0.0, resolve_ms_ = 0.0;
    long long segments_counted_ = 0, puts_counted_ = 0;

    GLuint deposit_ = 0, count_ = 0, level_ = 0, pixels_ = 0, clear_ = 0, resolve_ = 0;
    GLuint slots_[2] = {0, 0}; // one buffer per orientation, which keeps each under the GPU's limit
    GLuint stats_ = 0, groups_ = 0;
    GLuint image_ = 0;
    GLuint vao_ = 0;
};
