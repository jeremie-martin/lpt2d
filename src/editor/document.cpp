#include "document.h"

#include "scenes.h"
#include "serialize.h"

#include <cstdlib>
#include <filesystem>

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
    // "nan" can be typed into any number, and no limit holds it. Only what is not a number differs from itself.
    if (!(shot == shot)) shot = latest_;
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

bool failed(std::string* error, const std::string& why) {
    if (error) *error = "Cannot save: " + why;
    return false;
}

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

bool Document::save(std::string to, std::string* error, const Saving& how) {
    Shot checked = shot;
    ensure_scene_entity_ids(checked.scene);
    if (built_in_shot(to)) return failed(error, "Built-in shots are read-only. Choose another destination.");
    std::string why, published;
    if (!save_shot_json(checked, to, &why, how, &published)) return failed(error, why);

    shot = std::move(checked); // identical unless an object had no id yet
    path = how.mode == SaveMode::Version ? std::move(published) : std::move(to);
    saved_ = shot;
    commit(); // subsequent edits can always undo back to this version
    return true;
}
