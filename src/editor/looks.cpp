#include "looks.h"

#include "serialize.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace fs = std::filesystem;

const std::string& looks_directory() {
    static const std::string directory = LPT2D_LOOKS_DIR;
    return directory;
}

std::vector<LookPreset> look_presets(const std::string& directory) {
    std::vector<LookPreset> presets;
    std::error_code failed;
    for (fs::directory_iterator it(directory, failed), end; !failed && it != end; it.increment(failed))
        if (it->is_regular_file(failed) && it->path().extension() == ".json")
            presets.push_back({it->path().stem().string(), it->path().string()});
    std::sort(presets.begin(), presets.end(), [](const LookPreset& a, const LookPreset& b) { return a.name < b.name; });
    return presets;
}

std::optional<Look> load_look(const std::string& path, std::string* error) {
    std::ifstream file(path);
    if (!file) {
        if (error) *error = "Cannot open " + path;
        return std::nullopt;
    }
    const std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return try_parse_look_json(content, error);
}

std::string look_preset_path(const std::string& name, std::string* error, const std::string& directory) {
    const bool usable = !name.empty() && name.front() != ' ' && name.back() != ' ' &&
                        std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isalnum(c) || c == ' ' || c == '-' || c == '_'; });
    if (!usable) {
        if (error) *error = "A preset's name is letters, digits, spaces, - and _";
        return {};
    }
    return fs::path(directory) / (name + ".json");
}

bool save_look_preset(const Look& look, const std::string& name, std::string* error, const std::string& directory, bool replace) {
    const std::string path = look_preset_path(name, error, directory);
    if (path.empty()) return false;
    if (const std::string fault = look_fault(look); !fault.empty()) {
        if (error) *error = "Invalid look: " + fault;
        return false;
    }
    std::error_code ignored;
    fs::create_directories(directory, ignored);
    SaveMode mode = SaveMode::Create;
    if (replace && fs::exists(path, ignored)) {
        if (!fs::is_regular_file(fs::symlink_status(path, ignored)) || !load_look(path)) {
            if (error) *error = "Cannot replace this file. Choose a different preset name.";
            return false;
        }
        mode = SaveMode::Replace;
    }
    return write_file(path, [&](std::ostream& out) { out << look_to_json(look); }, error, mode);
}
