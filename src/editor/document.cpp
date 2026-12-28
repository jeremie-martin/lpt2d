#include "document.h"

#include "scenes.h"
#include "serialize.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <unistd.h>

namespace fs = std::filesystem;

void Document::open(Shot loaded, std::string from) {
    ensure_scene_entity_ids(loaded.scene);
    shot = std::move(loaded);
    path = std::move(from);
    history_.assign(1, shot);
    at_ = 0;
    saved_ = shot;
    latest_ = shot;
}

void Document::settle(double now_seconds, bool busy) {
    if (!(shot == latest_)) {
        latest_ = shot;
        changed_at_ = now_seconds;
    }
    if (!busy && now_seconds - changed_at_ >= kSettleSeconds)
        commit();
}

bool Document::commit() {
    if (shot == history_[at_])
        return false;
    history_.resize(at_ + 1); // a new step drops what could have been redone
    history_.push_back(shot);
    if (history_.size() > kMaxSteps)
        history_.pop_front();
    at_ = history_.size() - 1;
    latest_ = shot;
    return true;
}

bool Document::undo() {
    commit();
    if (at_ == 0)
        return false;
    shot = latest_ = history_[--at_];
    return true;
}

bool Document::redo() {
    if (commit() || !can_redo())
        return false;
    shot = latest_ = history_[++at_];
    return true;
}

namespace {

struct Version {
    std::string stem;
    uint64_t number = 0;
};

Version version_of(const fs::path& file) {
    std::string stem = file.stem().string();
    const size_t pos = stem.rfind("_v");
    if (pos != std::string::npos && pos > 0) {
        uint64_t number;
        const char* end = stem.data() + stem.size();
        const auto [next, ec] = std::from_chars(stem.data() + pos + 2, end, number);
        if (next == end && ec == std::errc{}) return {stem.substr(0, pos), number};
    }
    return {stem};
}

bool failed(std::string* error, const std::string& why) {
    if (error) *error = "Cannot save: " + why;
    return false;
}

// Publish in one step without replacing a file that appeared after the dialog.
// A no-replace rename also works on filesystems that do not support hard links.
std::error_code publish_new(const fs::path& staged, const fs::path& target) {
#ifdef RENAME_NOREPLACE
    if (renameat2(AT_FDCWD, staged.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0) return {};
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) return {errno, std::generic_category()};
#endif
    std::error_code ec;
    fs::create_hard_link(staged, target, ec);
    return ec;
}

// The listing gives us a starting number. A sibling can still appear before
// we publish the file, so claim its name with an operation that cannot replace.
std::error_code publish_version(const fs::path& folder, const fs::path& staged, fs::path& target) {
    std::error_code ec;
    Version last = version_of(target);
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".json") continue;
        const Version other = version_of(it->path());
        if (other.stem == last.stem) last.number = std::max(last.number, other.number);
    }
    if (ec) return ec;
    do {
        if (++last.number == 0) return std::make_error_code(std::errc::value_too_large);
        target.replace_filename(std::format("{}_v{:03}.json", last.stem, last.number));
        ec = publish_new(staged, target);
    } while (ec == std::errc::file_exists);
    return ec;
}

std::error_code replace_file(const fs::path& staged, const fs::path& target) {
    std::error_code ec;
    const auto status = fs::status(target, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return ec;
    if (fs::exists(status)) {
        if (!fs::is_regular_file(status)) return std::make_error_code(std::errc::invalid_argument);
        if (access(target.c_str(), W_OK) != 0) return {errno, std::generic_category()};
        fs::permissions(staged, status.permissions(), ec);
        if (ec) return ec;
    }
    fs::rename(staged, target, ec);
    return ec;
}

// Write beside the destination. Only the final rename or link makes a file visible to readers.
struct Staging {
    std::string directory;
    fs::path file;
    ~Staging() {
        std::error_code ignored;
        if (!file.empty()) {
            fs::remove(file, ignored);
            fs::remove(directory, ignored);
        }
    }
};

} // namespace

bool built_in_shot(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    const fs::path file(path);
    if (file.extension() == ".json" && fs::equivalent(file.parent_path(), LPT2D_SCENES_DIR, ec)) return true;
    // A different spelling, a symlink or even a hard link can name a shipped shot.
    for (const auto& entry : get_builtin_scenes())
        if (fs::equivalent(path, entry.path, ec)) return true;
    return false;
}

std::string Document::suggested_path() const {
    if (!path.empty() && !built_in_shot(path)) return path;
    std::string name = fs::path(path.empty() ? shot.name : path).filename().string();
    if (name.empty() || name == "." || name == "..") name = "shot";
    if (fs::path(name).extension() != ".json") name += ".json";
    const char* home = std::getenv("HOME");
    std::error_code ec;
    return ((home && *home ? fs::path(home) : fs::current_path(ec)) / name).string();
}

bool Document::save_version(std::string* error) {
    if (path.empty()) return failed(error, "Choose a file first");
    return save(suggested_path(), error, SaveMode::Version);
}

bool Document::save(std::string to, std::string* error, SaveMode mode) {
    Shot checked = shot;
    ensure_scene_entity_ids(checked.scene);
    std::error_code ec;
    fs::path target = to;
    if (mode == SaveMode::Replace && fs::is_symlink(target, ec)) {
        target = fs::canonical(target, ec);
        if (ec) return failed(error, to + ": " + ec.message());
    }
    if (built_in_shot(target)) return failed(error, "Built-in shots are read-only. Choose another destination.");
    const fs::path dir = target.has_parent_path() ? target.parent_path() : ".";
    Staging staged;
    staged.directory = (dir / ".lpt2d-XXXXXX").string();
    if (!mkdtemp(staged.directory.data())) return failed(error, dir.string() + ": " + std::generic_category().message(errno));
    staged.file = fs::path(staged.directory) / "shot.json";
    std::string why;
    // A short write (e.g. a full drive) must not cost the last good copy or clear the dirty flag.
    try {
        if (!save_shot_json(checked, staged.file.string(), &why) || !try_load_shot_json(staged.file.string(), &why))
            return failed(error, why);
    } catch (const std::exception& e) {
        return failed(error, e.what());
    }

    switch (mode) {
    case SaveMode::Create: ec = publish_new(staged.file, target); break;
    case SaveMode::Replace: ec = replace_file(staged.file, target); break;
    case SaveMode::Version: ec = publish_version(dir, staged.file, target); break;
    }
    if (ec) return failed(error, target.string() + ": " + ec.message());

    shot = std::move(checked); // identical unless an object had no id yet
    path = mode == SaveMode::Version ? target.string() : std::move(to);
    saved_ = shot;
    commit(); // subsequent edits can always undo back to this version
    return true;
}
