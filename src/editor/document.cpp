#include "document.h"

#include "serialize.h"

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

bool Document::save(const std::string& to, std::string* error) {
    Shot checked = shot;
    std::string why;
    if (!normalize_scene(checked.scene, &why)) {
        if (error) *error = "Cannot save: " + why;
        return false;
    }
    if (!save_shot_json(checked, to)) {
        if (error) *error = "Cannot write " + to;
        return false;
    }
    shot = std::move(checked); // identical unless an object had no id yet
    path = to;
    saved_ = shot;
    return true;
}
