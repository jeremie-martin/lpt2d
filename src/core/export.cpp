#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

#include "export.h"

#include <ostream>

bool export_png(const std::string& path, const uint8_t* rgb, int width, int height, SaveMode mode, std::string* error) {
    return write_file(path, [&](std::ostream& out) {
        const auto append = [](void* stream, void* data, int size) {
            static_cast<std::ostream*>(stream)->write(static_cast<const char*>(data), size);
        };
        if (!stbi_write_png_to_func(append, &out, width, height, 3, rgb, width * 3)) out.setstate(std::ios::failbit);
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
