#pragma once

// The shot being edited, its undo history and the file it lives in.
//
// The UI edits `shot` in place. Nothing has to announce a change: once a
// frame, `settle` compares the shot with the last history step, and a change
// that has stopped for a moment while no gesture is in progress becomes one
// undo step. A drag, a held slider or a run of wheel ticks therefore undo as
// one, and every authored field (scene, camera, canvas, look, trace) is
// covered alike.

#include "scene.h"

#include <deque>
#include <string>

// New files and numbered versions are published only if their names are still free.
enum class SaveMode { Create, Replace, Version };

bool built_in_shot(const std::string& path);

class Document {
public:
    Shot shot;
    std::string path; // where it was loaded from or last saved; empty for neither

    explicit Document(Shot initial = {}, std::string from = {}) { open(std::move(initial), std::move(from)); }

    // Replace the shot; history starts over.
    void open(Shot loaded, std::string from);

    // Call every frame. `busy`: a gesture, a held widget or a text field is still changing the shot.
    void settle(double now_seconds, bool busy);
    // Make the current shot a history step now, if it differs from the last one.
    bool commit();

    bool can_undo() const { return at_ > 0 || !(shot == history_[at_]); }
    bool can_redo() const { return at_ + 1 < history_.size(); }
    bool undo();
    bool redo();

    // Whether the shot differs from the file (or from the shot it was opened as).
    bool modified() const { return !(shot == saved_); }
    // A personal file name even for a built-in or an untitled shot.
    std::string suggested_path() const;
    // Only an explicitly confirmed replacement may overwrite an existing file.
    bool save(std::string to, std::string* error = nullptr, SaveMode mode = SaveMode::Create);
    // Write and switch to the next _vNNN.json, keeping the undo history.
    bool save_version(std::string* error = nullptr);

private:
    static constexpr size_t kMaxSteps = 200;
    static constexpr double kSettleSeconds = 0.3;

    std::deque<Shot> history_;
    size_t at_ = 0;
    Shot saved_;
    Shot latest_;           // the shot as last seen by settle
    double changed_at_ = 0; // when it last differed from the frame before
};
