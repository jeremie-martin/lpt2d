#pragma once

#include "staged_file.h"

#include <cstdint>
#include <span>
#include <string>

bool export_png(const std::string& path, std::span<const uint8_t> rgb, int width, int height,
                SaveMode mode = SaveMode::Replace, std::string* error = nullptr);
bool export_pfm(const std::string& path, const float* rgb, int width, int height, std::string* error = nullptr);
