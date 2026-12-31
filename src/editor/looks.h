#pragma once

// Look presets: looks kept as files, one per preset, in a directory. A file
// holds a whole look, written as the "look" object of a shot is, and is named
// after the preset. The directory that ships with the source holds a few that
// were tuned on the built-in shots; saving a preset adds a file to it.

#include "scene.h"
#include "staged_file.h"

#include <optional>
#include <string>
#include <vector>

struct LookPreset {
    std::string name;
    std::string path;
};

// The directory of the presets that come with the source.
const std::string& looks_directory();

// The presets in `directory`, by name. Files that are not looks are listed too: loading one says what is wrong with it.
std::vector<LookPreset> look_presets(const std::string& directory = looks_directory());
std::optional<Look> load_look(const std::string& path, std::string* error = nullptr);
// Resolve a preset name for confirmation or saving. Invalid names return an empty path.
std::string look_preset_path(const std::string& name, std::string* error, const std::string& directory = looks_directory());
// Write `look` as the preset `name`, optionally replacing an existing preset. A name is
// letters, digits, spaces, '-' and '_': it becomes a file name and nothing else.
bool save_look_preset(const Look& look, const std::string& name, std::string* error = nullptr,
                      const std::string& directory = looks_directory(), const Saving& how = SaveMode::Replace);
