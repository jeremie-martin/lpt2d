#pragma once
//
// Line-space accumulation: how traced ray segments become pixels.
//
// Drawing a segment pixel by pixel costs its length, for every ray. Here each
// segment is deposited onto O(log length) rays of a hierarchy, and a gather
// pass turns the deposits into pixels. The number of slots visited depends
// on the image size. Only slots that carried need their upper words read.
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
// Deposits are 32-bit fixed point per channel with random rounding. The hierarchy is
// resolved every 16 million rays at the latest, and the fixed-point step is
// sized so that a slot holds what as many rays bring that all run along one line.
// Rays that go along it again and again, between two mirrors, can still wrap one.
// That is found out, and the image has then to be made again with more room.
//
// Requires a current GL 4.3 context with GLEW initialised.

#include <GL/glew.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// What a frame's time goes to. Measuring it means waiting for the GPU after each step, which
// costs a little; counting segments and deposits also slows the deposits themselves, so the
// times of a counted frame are not those of a render.
enum class Profiling { Off, Times, Counts };

// A sampling method belongs to the renderer. The same choice is used for
// tracing and drawing every batch, including any retry after an overflow.
enum class Sampling { Standard, Weighted };
Sampling parse_sampling(std::string_view name);

struct RenderProfile {
    double trace_ms = 0.0, deposit_ms = 0.0, gather_ms = 0.0; // since the image was last sized
    long long segments = 0, deposits = 0;                     // with Profiling::Counts
    long long bytes = 0;                                      // of GPU memory held by line space
    long long extra_paths = 0;                                // EARS children beyond the primary, with Counts
};

// A piece of a ray as the tracer records it, in floats: start x and y, end x and y, colour at the start
// (3) and at the end (3), how far behind its start the ray meets its neighbours, and the primary
// index divided by 2^24. Drawing instead uses a random coordinate (trace.comp, "Output").
constexpr int kSegmentFloats = 12;
// An exponential replaces the end colour with a single optical depth.
// A packet adds three depths and the offset of its stratified samples.
enum class SegmentFormat { Exponential = 10, Paths = kSegmentFloats, Packet = 16 };
constexpr size_t segment_bytes(SegmentFormat format) {
    return static_cast<size_t>(format) * sizeof(float);
}
std::string segment_defines(Sampling sampling, SegmentFormat format);

class LineSpace {
public:
    struct View {
        float bounds_min_x, bounds_min_y;
        float scale;
        float offset_x, offset_y;
    };

    explicit LineSpace(Sampling sampling = Sampling::Standard) : sampling_(sampling) {}
    ~LineSpace();
    LineSpace(const LineSpace&) = delete;
    LineSpace& operator=(const LineSpace&) = delete;

    // Again for another size: only what depends on it is made anew, the programs stay.
    bool init(int width, int height, Profiling profiling = Profiling::Off);
    void shutdown();

    // Every fixed-size run of primaries has its own integer sums. Its
    // boundaries are independent of submissions and intermediate previews.
    int64_t remaining() const;
    // Deposit the segments the tracer wrote: `segments` holds LineSeg records
    // and `traced_count` their number.
    void deposit(GLuint segments, GLuint traced_count, size_t capacity, SegmentFormat format,
                 const View& view, int64_t rays, uint32_t children);
    int64_t pending() const { return pending_rays_; }
    // Previews can inspect the sum without emptying the hierarchy.
    enum class Resolve { Preview, Commit };
    void resolve(GLuint target_fbo, bool add, Resolve mode);
    // Empty it for a new image. `room` is how many times the usual a slot is to hold, at the cost
    // of as much coarser a step.
    void discard(double room = 1.0);
    // Whether a slot wrapped around since then: the image lacks light.
    bool overflowed() const { return overflowed_; }
    // A frame can span many resolves. Only its last one establishes
    // whether all its deposits and paths contributed to the image.
    void accept_counts();
    RenderProfile profile() const {
        return {0.0, deposit_ms_, resolve_ms_, accepted_.segments, accepted_.deposits, bytes_, accepted_.children};
    }

private:
    const Sampling sampling_;
    std::string shader_header(SegmentFormat format) const;
    GLuint build_deposit(SegmentFormat format) const;
    bool build_programs(bool counting);
    void release(); // everything but the programs
    void clear_slots(bool initialize = false);

    static constexpr int kLevels = 5; // lengths 1 to 16, see linespace_gather.comp
    static constexpr int kLongest = 1 << (kLevels - 1);
    GLuint level_base_[2 * kLevels] = {}; // first slot of each level, by orientation

    int width_ = 0, height_ = 0;
    int rows_[2] = {0, 0}, cols_[2] = {0, 0};
    GLuint slot_count_[2] = {}; // per orientation, padded to groups of 32 for clearing
    long long bytes_ = 0;
    size_t range_capacity_ = 0;
    int64_t pending_rays_ = 0;
    float scale_ = 1.0f; // units per unit of weight
    long long band_cells_ = 0; // start cells deposited in one pass, chosen for the GPU
    bool overflowed_ = false;
    bool profile_ = false; // Profiling::Times or Counts
    bool counting_ = false;
    double deposit_ms_ = 0.0, resolve_ms_ = 0.0;
    struct Counts { int64_t segments = 0, deposits = 0, children = 0; };
    Counts accepted_, attempt_;

    GLuint deposit_ = 0, packet_deposit_ = 0, count_ = 0, gather_ = 0, clear_ = 0, resolve_ = 0;
    GLuint slots_[2] = {0, 0}; // one buffer per orientation, which keeps each under the GPU's limit
    GLuint stats_ = 0, groups_ = 0;
    GLuint image_ = 0;
    GLuint vao_ = 0;
};
