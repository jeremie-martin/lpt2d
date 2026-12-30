#include "export.h"

#include <climits>
#include <cstdlib>
#include <ostream>

#ifdef LPT2D_HAS_LIBDEFLATE
#include <libdeflate.h>

// stb frees this buffer with free() and adds 57 bytes of PNG framing.
static unsigned char* compress_png(unsigned char* data, int length, int* written, int) {
    auto* compressor = libdeflate_alloc_compressor(1);
    if (!compressor) return nullptr;
    const size_t capacity = libdeflate_zlib_compress_bound(compressor, length);
    auto* buffer = capacity <= INT_MAX - 57 ? static_cast<unsigned char*>(std::malloc(capacity)) : nullptr;
    const size_t size = buffer ? libdeflate_zlib_compress(compressor, data, length, buffer, capacity) : 0;
    libdeflate_free_compressor(compressor);
    if (!size) {
        std::free(buffer);
        return nullptr;
    }
    *written = static_cast<int>(size);
    return buffer;
}
#define STBIW_ZLIB_COMPRESS compress_png
#endif

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

bool export_png(const std::string& path, std::span<const uint8_t> rgb, int width, int height,
                SaveMode mode, std::string* error) {
    // stb sums absolute signed bytes into an int to choose a filter. Leave
    // space for the filter bytes and compression overhead in its int offsets.
    const int64_t row = 3LL * width;
    if (width <= 0 || height <= 0 || row > INT_MAX / 128 || row + 1 > INT_MAX / 2 / height ||
        rgb.size() != size_t(row) * height) {
        if (error) *error = "Invalid RGB dimensions for " + path;
        return false;
    }
    return write_file(path, [&](std::ostream& out) {
        const auto append = [](void* stream, void* data, int size) {
            static_cast<std::ostream*>(stream)->write(static_cast<const char*>(data), size);
        };
        if (!stbi_write_png_to_func(append, &out, width, height, 3, rgb.data(), width * 3)) out.setstate(std::ios::failbit);
    }, error, mode);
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
