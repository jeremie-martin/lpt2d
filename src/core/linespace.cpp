#include "linespace.h"

#include "gl_shader_utils.h"
#include "shaders.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <numbers>
#include <string>

namespace {

// Border kept around the image so that light just outside still reaches the
// pixels at its edge.
constexpr int kMargin = 2;
constexpr int kLongest = 16; // rows of the longest ray of the hierarchy, a power of two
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

GLuint build_compute(const char* define, const char* body, const char* label) {
    std::string src = "#version 430 core\n" + segment_define();
    if (define) {
        src += "#define ";
        src += define;
        src += " 1\n";
    }
    src += body;
    return build_gl_program({{GL_COMPUTE_SHADER, src}}, label);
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

// Rows of rays an orientation holds below level `level`, or in total.
long long lines_below(int rows, int level) {
    // A one-row deposit has offset 0 or 1. Longer blocks use all offsets.
    long long lines = level > 1 ? 2LL * rows : 0;
    for (int l = 2; l < level; l *= 2)
        lines += static_cast<long long>(2 * l + 1) * (rows / l);
    return lines;
}

double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

std::string segment_define() { return "#define SEGMENT_FLOATS " + std::to_string(kSegmentFloats) + "\n"; }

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
    trace_ms_ = deposit_ms_ = resolve_ms_ = 0.0;
    segments_counted_ = puts_counted_ = 0;
    seed_ = 1;
    const int gw = width + 2 * kMargin, gh = height + 2 * kMargin;
    const auto whole = [](int n) { return (n + kLongest - 1) / kLongest * kLongest; };
    rows_[0] = whole(gh);
    cols_[0] = gw;
    rows_[1] = whole(gw);
    cols_[1] = gh;

    const auto word_bytes = static_cast<long long>(sizeof(uint32_t));
    GLint64 limit = 0;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &limit);
    for (int o = 0; o < 2; o++) {
        words_[o] = lines_below(rows_[o], 2 * kLongest) * cols_[o] * 3;
        if (words_[o] * word_bytes > limit || words_[o] > 0xFFFFFFFFLL) {
            std::cerr << "LineSpace: " << words_[o] * word_bytes << " bytes of slots exceed the GPU's buffer limit\n";
            shutdown();
            return false;
        }
    }
    band_cells_ = band_cells();
    profile_ = profiling != Profiling::Off;
    if (!build_programs(profiling == Profiling::Counts)) {
        shutdown();
        return false;
    }

    const long long slot_bytes = (words_[0] + words_[1]) * word_bytes;
    while (glGetError() != GL_NO_ERROR) {
    } // so that the check below sees only these allocations
    glGenBuffers(2, slots_);
    for (int o = 0; o < 2; o++) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, slots_[o]);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(words_[o] * word_bytes), nullptr,
                     GL_DYNAMIC_COPY);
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
    clear_slots();
    discard();

    image_ = make_float_texture(gw, gh);
    glGenVertexArrays(1, &vao_);
    bytes_ = slot_bytes + 16LL * gw * gh;
    return true;
}

// Compiling them takes a fifth of a second, which would be felt at each change of the image's size.
bool LineSpace::build_programs(bool counting) {
    if (deposit_ && counting == counting_)
        return true;
    shutdown();
    // Counting is a shared counter written by every deposit, which slows them: not what is timed.
    counting_ = counting;
    deposit_ = build_compute(counting ? "COUNT" : nullptr, linespace_deposit_comp, "linespace_deposit.comp");
    count_ = build_compute("PASS_COUNT", linespace_deposit_comp, "linespace_deposit.comp (count)");
    level_ = build_compute("PASS_LEVEL", linespace_gather_comp, "linespace_gather.comp (level)");
    pixels_ = build_compute("PASS_PIXELS", linespace_gather_comp, "linespace_gather.comp (pixels)");
    clear_ = build_compute("PASS_CLEAR", linespace_gather_comp, "linespace_gather.comp (clear)");
    resolve_ = build_gl_program({{GL_VERTEX_SHADER, postprocess_vert}, {GL_FRAGMENT_SHADER, linespace_resolve_frag}}, "linespace_resolve");
    return deposit_ && count_ && level_ && pixels_ && clear_ && resolve_;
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
    for (GLuint p : {deposit_, count_, level_, pixels_, clear_, resolve_})
        if (p)
            glDeleteProgram(p);
    deposit_ = count_ = level_ = pixels_ = clear_ = resolve_ = 0;
}

void LineSpace::clear_slots() {
    // In a compute pass: glClearBufferData runs on the CPU in Mesa and took
    // 240 ms for 600 MB, against a few milliseconds for the gather itself.
    // Aim for 64 words per invocation. The shader takes its stride from the dispatch.
    constexpr int kGroups = 512, kWordsPerRow = kGroups * 64 * 64;
    glUseProgram(clear_);
    for (int o = 0; o < 2; o++) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, slots_[o]);
        glUniform1ui(loc(clear_, "uWords"), static_cast<GLuint>(words_[o]));
        glDispatchCompute(kGroups, static_cast<GLuint>((words_[o] + kWordsPerRow - 1) / kWordsPerRow), 1);
    }
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    glUseProgram(0);
}

void LineSpace::discard(double room) {
    if (pending_rays_ > 0) {
        clear_slots();
        const uint32_t none = 0;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, stats_);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof none, &none);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    pending_rays_ = 0;
    // A frame traced again is rounded the same way, whatever was drawn before it.
    seed_ = 1;
    overflowed_ = false;
    // Every ray of a flush can cross one slot at full brightness, along the diagonal.
    scale_ = static_cast<float>(4294967295.0 / (static_cast<double>(kFlushRays) * kColourBound * std::numbers::sqrt2 * room));
}

bool LineSpace::must_resolve_before(int64_t rays) const { return pending_rays_ > 0 && pending_rays_ + rays > kFlushRays; }

void LineSpace::deposit(GLuint segments, GLuint traced_count, size_t capacity, const View& view,
                        int64_t rays) {
    pending_rays_ += rays;

    double t0 = 0.0;
    if (profile_) {
        t0 = now_ms();
        glFinish(); // the trace that produced these segments
        trace_ms_ += now_ms() - t0;
        t0 = now_ms();
    }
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
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, groups_);
    glUseProgram(count_);
    glUniform1ui(loc(count_, "uCapacity"), static_cast<GLuint>(capacity));
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_COMMAND_BARRIER_BIT);

    glUseProgram(deposit_);
    glUniform1ui(loc(deposit_, "uCapacity"), static_cast<GLuint>(capacity));
    glUniform2f(loc(deposit_, "uResolution"), static_cast<float>(width_), static_cast<float>(height_));
    glUniform2f(loc(deposit_, "uBoundsMin"), view.bounds_min_x, view.bounds_min_y);
    glUniform2f(loc(deposit_, "uViewScale"), view.scale, view.scale);
    glUniform2f(loc(deposit_, "uViewOffset"), view.offset_x, view.offset_y);
    glUniform1f(loc(deposit_, "uMargin"), static_cast<float>(kMargin));
    glUniform1i(loc(deposit_, "uLmax"), kLongest);
    glUniform2i(loc(deposit_, "uRows"), rows_[0], rows_[1]);
    glUniform2i(loc(deposit_, "uCols"), cols_[0], cols_[1]);
    GLuint level_base[16] = {};
    for (int o = 0; o < 2; o++)
        for (int k = 0; (1 << k) <= kLongest; k++)
            level_base[8 * o + k] = static_cast<GLuint>(lines_below(rows_[o], 1 << k) * cols_[o]);
    glUniform1uiv(loc(deposit_, "uLevelBase"), 16, level_base);
    glUniform1f(loc(deposit_, "uScale"), scale_);
    glUniform1ui(loc(deposit_, "uSeed"), seed_++ * 0x9E3779B9u);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, segments);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, slots_[0]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, slots_[1]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, stats_);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, groups_);
    glUniform1i(loc(deposit_, "uIndexBands"), index_bands);
    glUniform2i(loc(deposit_, "uBandRows"), band_rows[0], band_rows[1]);
    for (int band = 0; band < bands; band++) {
        glUniform1i(loc(deposit_, "uBand"), band);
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
    if (counting_) {
        // Read and set back to nothing after every batch: a frame's deposits pass 32 bits.
        uint32_t counted[2] = {0, 0};
        const uint32_t nothing[2] = {0, 0};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, stats_);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, sizeof(uint32_t), sizeof(counted), counted);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, sizeof(uint32_t), sizeof(nothing), nothing);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        segments_counted_ += counted[0];
        puts_counted_ += counted[1];
    }
}

void LineSpace::resolve(GLuint target_fbo) {
    if (pending_rays_ == 0)
        return;
    const auto groups = [](long long n, int size) { return static_cast<GLuint>((n + size - 1) / size); };
    const double t0 = profile_ ? now_ms() : 0.0;
    glBindImageTexture(0, image_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);

    for (int o = 0; o < 2; o++) {
        const int rows = rows_[o], cols = cols_[o];
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, slots_[o]);
        const auto level_base = [&](int level) {
            return static_cast<GLuint>(lines_below(rows, level) * cols);
        };
        // From the top down, each level adds what the level above hands it.
        glUseProgram(level_);
        glUniform1i(loc(level_, "uCols"), cols);
        for (int c = kLongest / 2; c >= 2; c /= 2) {
            glUniform1i(loc(level_, "uLevel"), c);
            glUniform1ui(loc(level_, "uBase"), level_base(c));
            glUniform1ui(loc(level_, "uParentBase"), level_base(2 * c));
            glUniform1i(loc(level_, "uTop"), c == kLongest / 2);
            glDispatchCompute(groups(static_cast<long long>(cols) * (2 * c + 1), 64), rows / c, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        }

        glUseProgram(pixels_);
        glUniform1i(loc(pixels_, "uCols"), cols);
        glUniform1ui(loc(pixels_, "uParentBase"), level_base(2));
        glUniform1i(loc(pixels_, "uTop"), kLongest == 2);
        glUniform1i(loc(pixels_, "uOrient"), o);
        glUniform1i(loc(pixels_, "uRows"), rows_[o]);
        glDispatchCompute(groups(cols, 32), groups(rows, 4), 1);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    glViewport(0, 0, width_, height_);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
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

    clear_slots();
    pending_rays_ = 0;
    // Rays that cross one slot several times, or colours above the bound, can still wrap it.
    uint32_t wrapped = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, stats_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof wrapped, &wrapped);
    if (wrapped != 0) {
        overflowed_ = true;
        wrapped = 0;
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof wrapped, &wrapped);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    if (profile_) {
        glFinish();
        resolve_ms_ += now_ms() - t0;
    }
}
