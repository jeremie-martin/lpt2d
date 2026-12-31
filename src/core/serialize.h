#pragma once

#include "scene.h"
#include "staged_file.h"

#include <optional>
#include <string>
#include <string_view>

// Save shot to JSON file (current strict authored format). A scene the loader would refuse
// (validate_scene) is not written. Returns true on success; otherwise says why in `error`,
// or on stderr without one.
bool save_shot_json(const Shot& shot, const std::string& path, std::string* error = nullptr,
                    const Saving& how = SaveMode::Replace, std::string* published = nullptr);

// What save_shot_json writes, unchecked.
std::string shot_to_json(const Shot& shot);

// Try to load a shot from a JSON file in the current authored format.
std::optional<Shot> try_load_shot_json(const std::string& path, std::string* error = nullptr);

// Try to parse a shot from a JSON string in the current authored format.
std::optional<Shot> try_load_shot_json_string(std::string_view json_content, std::string* error = nullptr);

// Load a shot or throw std::runtime_error with the path and cause.
Shot load_shot_json(const std::string& path);

// A look on its own, written as the "look" object of a shot is: what a look
// preset file holds. Parsing is as strict as a shot's: every field, no other.
std::string look_to_json(const Look& look);
std::optional<Look> try_parse_look_json(std::string_view json_content, std::string* error = nullptr);
