#include "linespace.h"

#include "gl_shader_utils.h"
#include "shaders.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

// Border kept around the image so that light just outside still reaches the
// pixels at its edge.
constexpr int kMargin = 2;
constexpr int kTileWidth = 32; // columns gathered together
// Largest colour of a ray, which sets out with 1 on average over the spectrum: the wavelength
// table's peak with headroom.
constexpr double kColourBound = 8.0;
// Rays deposited between resolves. Resolving is the fixed cost, so this
// covers a typical frame.
constexpr int64_t kFlushRays = 16'000'000;
// The most start cells (rows times columns) whose slots are written in one pass over the
// segments: what the GPU's caches and memory pages hold at once against the passes it adds.
// On an Iris Xe, some 200 MB: from 1.1 to 1.6 million measure the same; 2.2 million is up to
// twice as slow at 1920x1080, and 0.2 million up to a quarter slower. A card with its own
// memory goes through the segments so fast that passes cost little, and gains from what fits
// its cache: on an RTX 4090 a frame takes 3.5 to 4.6 times less with 0.2 million, some 27 MB.
long long band_cells() {
    const auto* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    const bool nvidia = vendor && std::strstr(vendor, "NVIDIA");
    return nvidia ? 200'000 : 1'500'000;
}

GLint loc(GLuint program, const char* name) { return glGetUniformLocation(program, name); }

GLuint make_float_texture(int width, int height) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return tex;
}

double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

Sampling parse_sampling(std::string_view name) {
    if (name == "standard") return Sampling::Standard;
    if (name == "weighted") return Sampling::Weighted;
    throw std::invalid_argument("unknown sampling method '" + std::string(name) + "'");
}

std::string segment_defines(Sampling sampling, SegmentFormat format) {
    std::string source = "#define SEGMENT_FLOATS " + std::to_string(static_cast<int>(format)) + "\n";
    if (sampling == Sampling::Weighted) source += "#define WEIGHTED_SAMPLING\n";
    if (format == SegmentFormat::Paths) source += "#define PATH_RECORDS\n";
    if (format == SegmentFormat::Packet) {
        source += "#define SPECTRAL_PACKET\n";
        source += packet_glsl;
    }
    return source;
}

LineSpace::~LineSpace() { shutdown(); }

bool LineSpace::init(int width, int height, Profiling profiling) {
    release(); // before anything is allocated
    if (width < 1 || height < 1) return false;
    // The accumulation texture includes the border. Check before adding it or rounding the grid.
    GLint side = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &side);
    if (width > side - 2 * kMargin || height > side - 2 * kMargin) return false;
    // What it takes is worked out, and refused if the GPU has no buffer that large, before anything is made.
    width_ = width;
    height_ = height;
    deposit_ms_ = resolve_ms_ = 0.0;
    accepted_ = {};
    const int gw = width + 2 * kMargin, gh = height + 2 * kMargin;
    const auto whole = [](int n) { return (n + kLongest - 1) / kLongest * kLongest; };
    rows_[0] = whole(gh);
    cols_[0] = gw;
    rows_[1] = whole(gw);
    cols_[1] = gh;

    long long bytes[2];
    GLint64 limit = 0;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &limit);
    for (int o = 0; o < 2; o++) {
        long long slots = 0;
        for (int k = 0; k < kLevels; k++) {
            level_base_[kLevels * o + k] = static_cast<GLuint>(slots);
            const int length = 1 << k;
            // Single rows keep only offsets 0 and 1. Longer blocks use every offset.
            const int offsets = length == 1 ? 2 : 2 * length + 1;
            slots += static_cast<long long>(rows_[o] / length) * cols_[o] * offsets;
        }
        // Three word planes and four bits per slot (linespace_slots.glsl).
        // One invocation clears 32 slots, whose tags fill one uvec4.
        slots = (slots + 31) / 32 * 32;
        const long long words = slots * 3 + slots / 8;
        bytes[o] = words * static_cast<long long>(sizeof(uint32_t));
        if (bytes[o] > limit || words > 0xFFFFFFFFLL) {
            std::cerr << "LineSpace: " << bytes[o] << " bytes of slots exceed the GPU's buffer limit\n";
            shutdown();
            return false;
        }
        slot_count_[o] = static_cast<GLuint>(slots);
    }
    band_cells_ = band_cells();
    profile_ = profiling != Profiling::Off;
    if (!build_programs(profiling == Profiling::Counts)) {
        shutdown();
        return false;
    }

    const long long slot_bytes = bytes[0] + bytes[1];
    while (glGetError() != GL_NO_ERROR) {
    } // so that the check below sees only these allocations
    glGenBuffers(2, slots_);
    for (int o = 0; o < 2; o++) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, slots_[o]);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes[o]), nullptr, GL_DYNAMIC_COPY);
    }
    const uint32_t zero[4] = {0, 0, 0, 0};
    for (GLuint* small : {&stats_, &groups_}) {
        glGenBuffers(1, small);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, *small);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(zero), zero, GL_DYNAMIC_COPY);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    if (glGetError() != GL_NO_ERROR) {
        std::cerr << "LineSpace: could not allocate " << slot_bytes << " bytes of slots\n";
        shutdown();
        return false;
    }
    clear_slots(true);
    discard();

    image_ = make_float_texture(gw, gh);
    glGenVertexArrays(1, &vao_);
    bytes_ = slot_bytes + 16LL * gw * gh;
    return true;
}

std::string LineSpace::shader_header(SegmentFormat format) const {
    return "#version 430 core\n" + segment_defines(sampling_, format) +
           "#define LEVELS " + std::to_string(kLevels) + "\n" +
           "#define TILE_WIDTH " + std::to_string(kTileWidth) + "\n" +
           "#define TILE_HEIGHT " + std::to_string(kLongest / 2) + "\n";
}

GLuint LineSpace::build_deposit(SegmentFormat format) const {
    // Counting is a shared counter written by every deposit, which slows them: not what is timed.
    std::string source = shader_header(format);
    if (counting_) source += "#define COUNT\n";
    source += linespace_slots_glsl;
    source += linespace_deposit_comp;
    return build_gl_program({{GL_COMPUTE_SHADER, source}}, "linespace_deposit.comp");
}

// Compiling them takes a fifth of a second, which would be felt at each change of the image's size.
bool LineSpace::build_programs(bool counting) {
    if (deposit_ && counting == counting_)
        return true;
    shutdown();
    const std::string header = shader_header(SegmentFormat::Exponential);
    const auto compute = [&](const char* define, const std::string& body, const char* label) {
        return build_gl_program({{GL_COMPUTE_SHADER, header + define + body}}, label);
    };
    counting_ = counting;
    const std::string slots = linespace_slots_glsl;
    deposit_ = build_deposit(SegmentFormat::Exponential);
    count_ = compute("#define PASS_COUNT\n", linespace_deposit_comp, "linespace_deposit.comp (count)");
    gather_ = compute("", slots + linespace_gather_comp, "linespace_gather.comp");
    clear_ = compute("#define PASS_CLEAR\n", linespace_gather_comp, "linespace_gather.comp (clear)");
    resolve_ = build_gl_program({{GL_VERTEX_SHADER, postprocess_vert}, {GL_FRAGMENT_SHADER, linespace_resolve_frag}}, "linespace_resolve");
    return deposit_ && count_ && gather_ && clear_ && resolve_;
}

void LineSpace::release() {
    for (GLuint b : {slots_[0], slots_[1], stats_, groups_})
        if (b)
            glDeleteBuffers(1, &b);
    if (image_)
        glDeleteTextures(1, &image_);
    if (vao_)
        glDeleteVertexArrays(1, &vao_);
    slots_[0] = slots_[1] = stats_ = groups_ = image_ = vao_ = 0;
    pending_rays_ = 0;
    bytes_ = 0;
    range_capacity_ = 0;
}

void LineSpace::shutdown() {
    release();
    for (GLuint p : {deposit_, packet_deposit_, count_, gather_, clear_, resolve_})
        if (p)
            glDeleteProgram(p);
    deposit_ = packet_deposit_ = count_ = gather_ = clear_ = resolve_ = 0;
}

void LineSpace::clear_slots(bool initialize) {
    // In a compute pass: glClearBufferData runs on the CPU in Mesa and took
    // 240 ms for 600 MB, against a few milliseconds for the gather itself.
    constexpr GLuint kGroups = 512, kSlotsPerGroup = 64 * 32;
    glUseProgram(clear_);
    glUniform1i(loc(clear_, "uInitialize"), initialize);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, stats_);
    for (int o = 0; o < 2; o++) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, slots_[o]);
        glUniform1ui(loc(clear_, "uSlotCount"), slot_count_[o]);
        const GLuint groups = (slot_count_[o] + kSlotsPerGroup - 1) / kSlotsPerGroup;
        glDispatchCompute(std::min(kGroups, groups), (groups + kGroups - 1) / kGroups, 1);
    }
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    glUseProgram(0);
}

void LineSpace::discard(double room) {
    attempt_ = {};
    if (pending_rays_ > 0) {
        clear_slots();
        const uint32_t none = 0;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, stats_);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof none, &none);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    pending_rays_ = 0;
    overflowed_ = false;
    // Every ray of a flush can cross one slot at full brightness, along the diagonal.
    scale_ = static_cast<float>(4294967295.0 / (static_cast<double>(kFlushRays) * kColourBound * std::numbers::sqrt2 * room));
}

int64_t LineSpace::remaining() const { return kFlushRays - pending_rays_; }

void LineSpace::accept_counts() {
    accepted_.segments += attempt_.segments;
    accepted_.deposits += attempt_.deposits;
    accepted_.children += attempt_.children;
    attempt_ = {};
}

uint32_t LineSpace::deposit(GLuint segments, GLuint traced_count, size_t capacity, SegmentFormat format,
                            const View& view, int64_t rays, uint32_t children) {
    GLuint& program = format == SegmentFormat::Packet ? packet_deposit_ : deposit_;
    if (!program) {
        program = build_deposit(format);
        if (!program) throw std::runtime_error("LineSpace: the deposit shader did not compile");
    }
    const double t0 = profile_ ? now_ms() : 0.0;
    // Once for each band of rows (linespace_deposit.comp): as many rows as keep the slots of
    // a band within what the GPU reaches at once.
    int band_rows[2], bands = 1;
    for (int o = 0; o < 2; o++) {
        // Bands of one size, a multiple of the longest block.
        const long long cells = static_cast<long long>(rows_[o]) * cols_[o];
        const int count = static_cast<int>((cells + band_cells_ - 1) / band_cells_);
        band_rows[o] = (rows_[o] / count + kLongest - 1) / kLongest * kLongest;
        band_rows[o] = std::max(band_rows[o], kLongest);
        bands = std::max(bands, (rows_[o] + band_rows[o] - 1) / band_rows[o]);
    }
    // With many bands it pays to cache one word per segment after the dispatch command.
    const bool index_bands = bands >= 8;
    if (index_bands && capacity > range_capacity_) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, groups_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>((3 + capacity) * sizeof(uint32_t)),
                     nullptr, GL_DYNAMIC_COPY);
        check_gl("LineSpace: the GPU cannot hold the segment band ranges");
        bytes_ += static_cast<long long>(capacity - range_capacity_) * 4;
        range_capacity_ = capacity;
    }

    // Dispatch over the segments traced, not over the buffer's capacity.
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, traced_count);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, groups_);
    glUseProgram(count_);
    glUniform1ui(loc(count_, "uCapacity"), static_cast<GLuint>(capacity));
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_COMMAND_BARRIER_BIT);

    glUseProgram(program);
    glUniform1ui(loc(program, "uCapacity"), static_cast<GLuint>(capacity));
    glUniform2f(loc(program, "uResolution"), static_cast<float>(width_), static_cast<float>(height_));
    glUniform2f(loc(program, "uBoundsMin"), view.bounds_min_x, view.bounds_min_y);
    glUniform1f(loc(program, "uViewScale"), view.scale);
    glUniform2f(loc(program, "uViewOffset"), view.offset_x, view.offset_y);
    glUniform1f(loc(program, "uMargin"), static_cast<float>(kMargin));
    glUniform2i(loc(program, "uRows"), rows_[0], rows_[1]);
    glUniform2i(loc(program, "uCols"), cols_[0], cols_[1]);
    glUniform2uiv(loc(program, "uSlotCount"), 1, slot_count_);
    glUniform1uiv(loc(program, "uLevelBase"), 2 * kLevels, level_base_);
    glUniform1f(loc(program, "uScale"), scale_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, segments);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, slots_[0]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, slots_[1]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, stats_);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, groups_);
    glUniform1i(loc(program, "uIndexBands"), index_bands);
    glUniform2i(loc(program, "uBandRows"), band_rows[0], band_rows[1]);
    for (int band = 0; band < bands; band++) {
        glUniform1i(loc(program, "uBand"), band);
        glDispatchComputeIndirect(0);
        if (index_bands && band == 0)
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT); // later bands read the ranges
    }
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT); // the counts are read back
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, 0);
    glUseProgram(0);
    if (profile_) {
        glFinish();
        deposit_ms_ += now_ms() - t0;
    }
    // PASS_COUNT suppresses every band of a truncated batch. Queue the
    // entire draw before asking the CPU whether it needs to retry.
    uint32_t actual = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, traced_count);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof actual, &actual);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    check_gl("LineSpace: could not read segment count");
    if (actual > capacity) return actual;
    pending_rays_ += rays;
    if (counting_) {
        // Read and set back to nothing after every batch: a frame's deposits pass 32 bits.
        uint32_t counted[2] = {0, 0};
        const uint32_t nothing[2] = {0, 0};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, stats_);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, sizeof(uint32_t), sizeof(counted), counted);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, sizeof(uint32_t), sizeof(nothing), nothing);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        attempt_.segments += counted[0];
        attempt_.deposits += counted[1];
        attempt_.children += children;
    }
    return actual;
}

void LineSpace::resolve(GLuint target_fbo, bool add, Resolve mode) {
    if (pending_rays_ == 0)
        return;
    const auto groups = [](long long n, int size) { return static_cast<GLuint>((n + size - 1) / size); };
    const double t0 = profile_ ? now_ms() : 0.0;
    glBindImageTexture(0, image_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);

    glUseProgram(gather_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, stats_);
    for (int o = 0; o < 2; o++) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, slots_[o]);
        glUniform1ui(loc(gather_, "uSlotCount"), slot_count_[o]);
        glUniform1i(loc(gather_, "uCols"), cols_[o]);
        glUniform1i(loc(gather_, "uOrient"), o);
        glUniform1uiv(loc(gather_, "uLevelBase"), kLevels, level_base_ + o * kLevels);
        glDispatchCompute(groups(cols_[o], kTileWidth), rows_[o] / (kLongest / 2), 1);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT |
                        GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    glViewport(0, 0, width_, height_);
    if (add) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
    } else {
        glDisable(GL_BLEND);
    }
    glUseProgram(resolve_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, image_);
    glUniform1i(loc(resolve_, "uImage"), 0);
    glUniform1i(loc(resolve_, "uMargin"), kMargin);
    glUniform1f(loc(resolve_, "uInvScale"), 1.0f / scale_);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);

    if (mode == Resolve::Commit) {
        clear_slots();
        pending_rays_ = 0;
    }
    // Rays that cross one slot several times, or colours above the bound, can still wrap it.
    uint32_t wrapped = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, stats_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof wrapped, &wrapped);
    if (wrapped != 0) {
        overflowed_ = true;
        // The clear pass needs the wrap flag to clear all planes, even
        // after their tags wrap. A preview has yet to clear its slots.
        if (mode == Resolve::Commit) {
            wrapped = 0;
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof wrapped, &wrapped);
        }
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    if (profile_) {
        glFinish();
        resolve_ms_ += now_ms() - t0;
    }
}
