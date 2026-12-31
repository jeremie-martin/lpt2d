#pragma once

#include "staged_file.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

// Whether an RGB image of that size, held in `bytes`, is one export_png writes: not empty, not larger than
// the encoder counts in an int, and as many bytes as it says.
bool png_fits(int width, int height, size_t bytes);

bool export_png(const std::string& path, std::span<const uint8_t> rgb, int width, int height,
                const Saving& how = SaveMode::Replace, std::string* error = nullptr);
bool export_pfm(const std::string& path, const float* rgb, int width, int height, std::string* error = nullptr);
