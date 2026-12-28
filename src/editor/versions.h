#pragma once

#include "document.h"

#include <filesystem>
#include <string>
#include <vector>

// Base file first, then numeric order, even when opened on an older version.
std::vector<std::filesystem::path> shot_versions(const std::filesystem::path& current);

bool strip_enabled();
bool remember_strip(bool enabled, std::string& error);

// Rename beside the old file without replacing anything. Keep edits and history
// even when renaming the open file. Trash is only offered for closed files.
bool can_rename_version(const Document& doc, const std::filesystem::path& file);
bool rename_version(Document& doc, const std::filesystem::path& file, std::string name, std::string& error);
bool can_trash_version(const Document& doc, const std::filesystem::path& file);
bool trash_version(const Document& doc, const std::filesystem::path& file, std::string& error);
