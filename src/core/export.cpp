#include "export.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cstdlib>
#include <future>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

int paeth(int left, int up, int corner) {
    const int dl = std::abs(up - corner), du = std::abs(left - corner);
    const int dc = std::abs(left + up - 2 * corner);
    return dl <= du && dl <= dc ? left : du <= dc ? up : corner;
}

enum Predictor : uint8_t { Raw, Sub, Up, Average, Paeth };

template <Predictor p>
int filter(const uint8_t* src, const uint8_t* above, int bytes, uint8_t* out = nullptr) {
    const auto residual = [&](int i, int left, int corner) {
        const int up = above ? above[i] : 0;
        int prediction = 0;
        if constexpr (p == Sub) prediction = left;
        if constexpr (p == Up) prediction = up;
        if constexpr (p == Average) prediction = (left + up) / 2;
        if constexpr (p == Paeth) prediction = paeth(left, up, corner);
        const int diff = src[i] - prediction;
        if (out) out[i] = static_cast<uint8_t>(diff);
        return std::abs(static_cast<int8_t>(diff));
    };
    int score = 0;
    for (int i = 0; i < 3; ++i) score += residual(i, 0, 0);
    for (int i = 3; i < bytes; ++i) score += residual(i, src[i - 3], above ? above[i - 3] : 0);
    return score;
}

void filter_row(const uint8_t* src, const uint8_t* above, int bytes, uint8_t* dest) {
    // Choose the smallest sum of absolute signed residuals. Keep the
    // costliest prediction so we never have to compute it twice.
    uint8_t* out = dest + 1;
    const std::array costs{
        filter<Raw>(src, above, bytes), filter<Sub>(src, above, bytes), filter<Up>(src, above, bytes),
        filter<Average>(src, above, bytes), filter<Paeth>(src, above, bytes, out),
    };
    *dest = static_cast<uint8_t>(std::min_element(costs.begin(), costs.end()) - costs.begin());
    switch (*dest) {
    case Raw: std::copy_n(src, bytes, out); break;
    case Sub: filter<Sub>(src, above, bytes, out); break;
    case Up: filter<Up>(src, above, bytes, out); break;
    case Average: filter<Average>(src, above, bytes, out); break;
    }
}

using ChunkType = const char (&)[5];

uint32_t checksum(ChunkType type, std::span<const uint8_t> data) {
    const auto crc = crc32(0, reinterpret_cast<const uint8_t*>(type), 4);
    // zlib treats a null pointer as a request to reset the checksum.
    return data.empty() ? crc : crc32(crc, data.data(), static_cast<uInt>(data.size()));
}

struct Strip {
    std::vector<uint8_t> data;
    uint32_t adler = 1;
    uint32_t crc = 0;
    int bytes = 0;
};

// PNG uses one zlib stream. Each strip contributes raw DEFLATE blocks,
// byte-aligned by a sync flush. Only the very last block ends the stream.
// A fresh dictionary per strip is free for run-length coding.
class Deflater {
    z_stream z{};

public:
    Deflater() {
        if (deflateInit2(&z, Z_BEST_SPEED, Z_DEFLATED, -MAX_WBITS, 8, Z_RLE) != Z_OK)
            throw std::runtime_error("Cannot initialize PNG compressor");
    }
    ~Deflater() { deflateEnd(&z); }
    Deflater(const Deflater&) = delete;
    Deflater& operator=(const Deflater&) = delete;

    void compress(Strip& strip, uint8_t* src, int bytes, bool last) {
        strip.bytes = bytes;
        strip.adler = adler32(1, src, bytes);
        z.next_in = src;
        z.avail_in = bytes;
        // Allow space for the sync marker. A flush can exceed deflateBound.
        for (;;) {
            const size_t offset = strip.data.size();
            strip.data.resize(offset + deflateBound(&z, z.avail_in) + 16);
            z.next_out = strip.data.data() + offset;
            z.avail_out = static_cast<uInt>(strip.data.size() - offset);
            const int status = deflate(&z, last ? Z_FINISH : Z_SYNC_FLUSH);
            strip.data.resize(z.total_out);
            if (last ? status == Z_STREAM_END : status == Z_OK && z.avail_out) break;
            if (status != Z_OK) throw std::runtime_error("PNG compression failed");
        }
        strip.crc = checksum("IDAT", strip.data);
        if (deflateReset(&z) != Z_OK) throw std::runtime_error("Cannot reset PNG compressor");
    }
};

std::vector<Strip> encode(const uint8_t* rgb, int stride, int height) {
    // Fixed strip boundaries keep the file independent of worker count.
    const int rows = std::max(1, (64 * 1024) / (stride + 1));
    const int count = (height + rows - 1) / rows;
    std::vector<Strip> strips(count);
    std::atomic<int> next{0};
    const auto worker = [&] {
        Deflater compressor;
        std::vector<uint8_t> buffer(std::min(rows, height) * (stride + 1));
        for (int i = next++; i < count; i = next++) {
            const int first = i * rows, last = std::min(first + rows, height);
            for (int y = first; y < last; ++y) {
                const auto* row = rgb + y * stride;
                filter_row(row, y ? row - stride : nullptr, stride, buffer.data() + (y - first) * (stride + 1));
            }
            compressor.compress(strips[i], buffer.data(), (last - first) * (stride + 1), i == count - 1);
        }
    };
    const int threads = std::min(count, static_cast<int>(std::thread::hardware_concurrency()));
    std::vector<std::future<void>> workers;
    for (int i = 1; i < threads; ++i) workers.push_back(std::async(worker));
    worker();
    for (auto& task : workers) task.get();
    return strips;
}

std::array<uint8_t, 4> big_endian(uint32_t n) {
    return {uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n)};
}

void chunk(std::ostream& out, ChunkType type, std::span<const uint8_t> data, std::optional<uint32_t> crc = {}) {
    const auto write = [&](std::span<const uint8_t> bytes) {
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write(big_endian(static_cast<uint32_t>(data.size())));
    out.write(type, 4);
    if (!data.empty()) write(data);
    write(big_endian(crc ? *crc : checksum(type, data)));
}

void write_png(std::ostream& out, const uint8_t* rgb, int width, int height) {
    out.write("\x89PNG\r\n\x1a\n", 8);
    std::array<uint8_t, 13> header{};
    const auto w = big_endian(width), h = big_endian(height);
    std::copy(w.begin(), w.end(), header.begin());
    std::copy(h.begin(), h.end(), header.begin() + 4);
    header[8] = 8; // bits per channel
    header[9] = 2; // RGB
    chunk(out, "IHDR", header);

    constexpr uint8_t zlib_header[] = {0x78, 0x01}; // DEFLATE, 32 KiB window, fastest compression
    chunk(out, "IDAT", zlib_header);
    uLong adler = 1;
    for (const Strip& strip : encode(rgb, width * 3, height)) {
        adler = adler32_combine(adler, strip.adler, strip.bytes);
        chunk(out, "IDAT", strip.data, strip.crc);
    }
    chunk(out, "IDAT", big_endian(adler));
    chunk(out, "IEND", {});
}

} // namespace

bool png_fits(int width, int height, size_t bytes) {
    // Both the worst possible filter score and offsets including one
    // filter byte per row must fit in an int. Keep the 1 GiB image limit.
    const int64_t row = 3LL * width;
    return width > 0 && height > 0 && row <= INT_MAX / 128 && row + 1 <= INT_MAX / 2 / height && bytes == size_t(row) * height;
}

bool export_png(const std::string& path, std::span<const uint8_t> rgb, int width, int height,
                const Saving& how, std::string* error) {
    if (!png_fits(width, height, rgb.size())) {
        if (error) *error = "Invalid RGB dimensions for " + path;
        return false;
    }
    return write_file(path, [&](std::ostream& out) {
        write_png(out, rgb.data(), width, height);
    }, error, how);
}

// Portable float map: rows bottom-up, little-endian.
bool export_pfm(const std::string& path, const float* rgb, int width, int height, std::string* error) {
    return write_file(path, [&](std::ostream& out) {
        out << "PF\n" << width << " " << height << "\n-1.0\n";
        const size_t row = (size_t)width * 3 * sizeof(float);
        for (int y = height - 1; y >= 0 && out; --y)
            out.write(reinterpret_cast<const char*>(rgb) + (size_t)y * row, (std::streamsize)row);
    }, error);
}
