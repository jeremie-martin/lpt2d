#include "document.h"

#include "serialize.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdlib>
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
        fs::create_hard_link(staged, target, ec);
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

bool Document::save(const std::string& to, std::string* error) {
    return write(to, true, error);
}

bool Document::save_version(std::string* error) {
    if (path.empty()) return failed(error, "Choose a file first");
    return write(path, false, error);
}

bool Document::write(std::string to, bool replace, std::string* error) {
    Shot checked = shot;
    ensure_scene_entity_ids(checked.scene);
    std::error_code ec;
    fs::path target = to;
    if (replace && fs::is_symlink(target, ec)) {
        target = fs::canonical(target, ec);
        if (ec) return failed(error, to + ": " + ec.message());
    }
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

    ec = replace ? replace_file(staged.file, target) : publish_version(dir, staged.file, target);
    if (ec) return failed(error, target.string() + ": " + ec.message());

    shot = std::move(checked); // identical unless an object had no id yet
    path = replace ? std::move(to) : target.string();
    saved_ = shot;
    commit(); // subsequent edits can always undo back to this version
    return true;
}
