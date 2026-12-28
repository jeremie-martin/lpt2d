#include "versions.h"

#include "scenes.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

std::vector<fs::path> shot_versions(const fs::path& current) {
    if (current.empty()) return {};
    const std::string stem = version_of(current).stem;
    const fs::path folder = current.parent_path();
    std::vector<fs::path> files{current};
    const auto scan = [&](const fs::path& dir) {
        std::error_code ec;
        for (fs::directory_iterator it(dir.empty() ? "." : dir, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path path = dir / it->path().filename();
            std::error_code ignored;
            if (path != current && path.extension() == ".json" && version_of(path).stem == stem && it->is_regular_file(ignored))
                files.push_back(path);
        }
    };
    scan(folder);
    // A built-in's personal versions live in HOME. An actual base file there takes precedence.
    const char* home = std::getenv("HOME");
    std::error_code ec;
    if (home && *home && (folder == LPT2D_SCENES_DIR || folder == home) &&
        !fs::exists(fs::path(home) / (stem + ".json"), ec) && !ec) {
        if (folder == LPT2D_SCENES_DIR) scan(home);
        else {
            for (const auto& entry : get_builtin_scenes())
                if (entry.name == stem) files.emplace_back(entry.path);
        }
    }
    std::sort(files.begin(), files.end(), [&](const fs::path& a, const fs::path& b) {
        if ((a.stem() == stem) != (b.stem() == stem)) return a.stem() == stem;
        const auto x = version_of(a).number, y = version_of(b).number;
        return x == y ? a < b : x < y;
    });
    return files;
}

namespace {

fs::path preference() {
    const char* config = std::getenv("XDG_CONFIG_HOME");
    if (config && fs::path(config).is_absolute()) return fs::path(config) / "lpt2d/version-strip";
    const char* home = std::getenv("HOME");
    return home && *home ? fs::path(home) / ".config/lpt2d/version-strip" : fs::path{};
}

// Use the desktop's own trash service only where installed. Never unlink a shot.
constexpr char kTrash[] = "/usr/bin/gio";

} // namespace

bool strip_enabled() {
    std::string value;
    std::ifstream(preference()) >> value;
    return value != "hidden";
}

bool remember_strip(bool enabled, std::string& error) {
    const auto file = preference();
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (ec || fs::is_symlink(file, ec)) {
        error = "Cannot save the version strip preference";
        return false;
    }
    return write_file(file, [&](std::ostream& out) { out << (enabled ? "visible\n" : "hidden\n"); }, &error);
}

bool can_rename_version(const Document& doc, const fs::path& file) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(file, ec)) || built_in_shot(file)) return false;
    return file == doc.path || (!fs::equivalent(file, doc.path, ec) && !ec);
}

bool rename_version(Document& doc, const fs::path& file, std::string name, std::string& error) {
    if (name.empty() || name.front() == '.' || name.find('/') != std::string::npos || name.find('\0') != std::string::npos) {
        error = "Choose a file name in this folder.";
        return false;
    }
    if (!name.ends_with(".json")) name += ".json";
    const fs::path to = file.parent_path() / name;
    if (!can_rename_version(doc, file) || built_in_shot(to)) {
        error = "Cannot rename this file.";
        return false;
    }
    if (file == to) return true;
    // Checking for existence before a plain rename would race another writer.
    if (renameat2(AT_FDCWD, file.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) != 0) {
        error = std::error_code(errno, std::generic_category()).message();
        return false;
    }
    if (file == doc.path) doc.path = to.string();
    return true;
}

bool can_trash_version(const Document& doc, const fs::path& file) {
    return file != doc.path && can_rename_version(doc, file) && access(kTrash, X_OK) == 0;
}

bool trash_version(const Document& doc, const fs::path& file, std::string& error) {
    if (can_trash_version(doc, file)) {
        std::string program(kTrash), trash("trash"), separator("--"), path(file);
        char* args[] = {program.data(), trash.data(), separator.data(), path.data(), nullptr};
        pid_t pid;
        if (posix_spawn(&pid, kTrash, nullptr, nullptr, args, environ) == 0) {
            int status;
            pid_t result;
            do result = waitpid(pid, &status, 0);
            while (result < 0 && errno == EINTR);
            if (result == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
        }
    }
    error = "Cannot move this file to the desktop trash.";
    return false;
}
