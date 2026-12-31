#include "export.h"

#include <climits>
#include <cstdlib>
#include <new>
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
#define STBIW_CRC32(data, size) libdeflate_crc32(0, data, size)
#endif

// stb goes on writing after an allocation that failed: such a one ends the export instead, and what
// was allocated before it is lost.
static void* allocated(void* memory) {
    if (!memory) throw std::bad_alloc();
    return memory;
}
#define STBIW_MALLOC(size) allocated(std::malloc(size))
#define STBIW_REALLOC(memory, size) allocated(std::realloc(memory, size))
#define STBIW_FREE(memory) std::free(memory)

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

bool png_fits(int width, int height, size_t bytes) {
    // stb sums absolute signed bytes into an int to choose a filter. Leave
    // space for the filter bytes and compression overhead in its int offsets.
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
        const auto append = [](void* stream, void* data, int size) {
            static_cast<std::ostream*>(stream)->write(static_cast<const char*>(data), size);
        };
        if (!stbi_write_png_to_func(append, &out, width, height, 3, rgb.data(), width * 3)) out.setstate(std::ios::failbit);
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
