// The Open dialog shows shots as pictures. Save As and Export use the same
// folder listing, with a click on a file filling in its name instead.
#include "app.h"
#include "widgets.h"

#include <imgui_stdlib.h>

#include <algorithm>
#include <filesystem>
#include <utility>

namespace fs = std::filesystem;

void draw_thumbnail(Bounds rect, unsigned texture, int width, int height) {
    const Vec2 center = (rect.min + rect.max) * 0.5f, size = rect.max - rect.min;
    const float scale = std::min(size.x / width, size.y / height);
    const Vec2 half = Vec2{(float)width, (float)height} * (0.5f * scale);
    ImGui::GetWindowDrawList()->AddImage(ImTextureRef((ImTextureID)texture), im(center - half), im(center + half), {0, 1}, {1, 0});
}

const Thumbnails::Tile* draw_file_thumbnail(App& app, const fs::path& path, Bounds rect) {
    const auto* picture = app.thumbnails.find(path);
    if (picture && picture->texture) {
        draw_thumbnail(rect, picture->texture, picture->width, picture->height);
    } else {
        const char* text = picture ? "No preview" : "...";
        const Vec2 pos = (rect.min + rect.max - vec(ImGui::CalcTextSize(text))) * 0.5f;
        ImGui::GetWindowDrawList()->AddText(im(pos), ImGui::GetColorU32(ImGuiCol_TextDisabled), text);
    }
    return picture;
}

namespace {

void list_folder(Prompt& prompt, const fs::path& folder) {
    prompt.listed = folder.string();
    prompt.directories.clear();
    prompt.files.clear();
    const char* extension = prompt.kind == Prompt::Export ? ".png" : ".json";
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.starts_with('.')) continue;
        std::error_code ignored; // skip broken links
        if (it->is_directory(ignored)) prompt.directories.push_back(name);
        else if (it->path().extension() == extension && it->is_regular_file(ignored)) prompt.files.push_back(name);
    }
    if (ec) prompt.error = "Cannot list " + folder.string() + ": " + ec.message();
    std::sort(prompt.directories.begin(), prompt.directories.end());
    std::sort(prompt.files.begin(), prompt.files.end());
}

bool tile(App& app, const fs::path& path, ImVec2 size) {
    const float s = app.dpi;
    const bool current = path == app.doc.path;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("shot", size);
    if (!ImGui::IsItemVisible()) return false;
    const bool hot = ImGui::IsItemHovered();
    ImDrawList& draw = *ImGui::GetWindowDrawList();
    const ImVec2 end{p.x + size.x, p.y + size.y};
    const float w = size.x - 8 * s, h = size.y - ImGui::GetTextLineHeight() - 14 * s;
    draw.AddRectFilled(p, end, ImGui::GetColorU32(hot ? ImGuiCol_ButtonHovered : current ? ImGuiCol_HeaderActive : ImGuiCol_FrameBg), 4 * s);
    draw.AddRectFilled({p.x + 4 * s, p.y + 4 * s}, {end.x - 4 * s, p.y + 4 * s + h}, IM_COL32(11, 12, 16, 255));
    const auto* picture = draw_file_thumbnail(app, path, {{p.x + 4 * s, p.y + 4 * s}, {end.x - 4 * s, p.y + 4 * s + h}});
    if (hot || current) draw.AddRect(p, end, current ? color::active : color::hovered, 4 * s, 0, 2 * s);
    const std::string label = file_caption(path.stem().string(), w - 10 * s);
    draw.AddText({p.x + 9 * s, p.y + 9 * s + h}, current ? color::active : ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
    if (hot) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetItemTooltip("%s%s%s", path.filename().c_str(), current ? " (open)" : "",
                              picture && !picture->error.empty() ? ("\n" + picture->error).c_str() : "");
    }
    return clicked;
}

bool pictures(App& app, const fs::path& folder, bool changed) {
    Prompt& prompt = app.prompt;
    const float s = app.dpi;
    const bool filtering = ImGui::InputTextWithHint("##filter", "Filter by name", &prompt.filter);
    if (filtering) prompt.error.clear();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", prompt.kind == Prompt::Compare ? "Click a shot to compare" : "Click a shot to open it");
    std::vector<const std::string*> matches;
    int current = 0;
    const fs::path active(app.doc.path);
    for (const auto& name : prompt.files) {
        if (!name.contains(prompt.filter)) continue;
        if (changed && active.parent_path() == folder && active.filename() == name) current = (int)matches.size();
        matches.push_back(&name);
    }

    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize;
    const int columns = std::max(1, (int)((available + gap) / (200 * s)));
    const float width = std::max(40 * s, std::floor((available + gap) / columns - gap));
    const float height = std::floor(width * 0.5625f + ImGui::GetTextLineHeight() + 10 * s);
    const float stride = height + ImGui::GetStyle().ItemSpacing.y;
    const int count = ((int)matches.size() + columns - 1) / columns;
    // Supply the scroll range even on the first (layout) pass of the modal.
    ImGui::SetNextWindowContentSize({0, count * stride});
    if (changed || filtering) ImGui::SetNextWindowScroll({0, filtering ? 0 : std::max(0, current / columns - 1) * stride});
    ImGui::BeginChild("pictures", {}, ImGuiChildFlags_None, ImGuiWindowFlags_AlwaysVerticalScrollbar);
    if (matches.empty()) ImGui::TextDisabled("No matching JSON files");
    bool accepted = false;
    ImGuiListClipper rows;
    rows.Begin(count, stride);
    while (rows.Step()) {
        for (int row = rows.DisplayStart; row < rows.DisplayEnd; ++row) {
            for (int col = 0; col < columns; ++col) {
                const int i = row * columns + col;
                if (i >= (int)matches.size()) break;
                if (col) ImGui::SameLine();
                const fs::path path = folder / *matches[i];
                ImGui::PushID(path.c_str());
                if (tile(app, path, {width, height})) {
                    prompt.text = path.string();
                    accepted = true;
                }
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
    return accepted;
}

} // namespace

bool browse(App& app, float width) {
    Prompt& prompt = app.prompt;
    const bool opening = prompt.browsing_shots();
    std::error_code ec;
    const fs::path typed(expand_home(prompt.text));
    const bool directory = fs::is_directory(typed, ec);
    fs::path folder = directory ? typed : typed.parent_path();
    if (folder.empty()) folder = ".";
    folder = fs::absolute(folder, ec);
    // A parent reached through a directory symlink is the target's parent.
    if (std::find(folder.begin(), folder.end(), "..") != folder.end()) {
        const auto resolved = fs::weakly_canonical(folder, ec);
        if (!ec) folder = resolved;
    } else folder = folder.lexically_normal();
    if (folder != folder.root_path() && folder.filename().empty()) folder = folder.parent_path();
    const bool changed = prompt.listed != folder.string();
    if (changed) {
        prompt.filter.clear();
        prompt.error.clear();
    }
    const auto modified = fs::last_write_time(folder, ec);
    if (changed || modified != prompt.listed_time) {
        list_folder(prompt, folder);
        prompt.listed_time = modified;
    }

    const float s = app.dpi;
    const float height = opening ? std::min(548 * s, ImGui::GetIO().DisplaySize.y * 0.67f) : 230 * s;
    const auto flags = ImGuiSelectableFlags_NoAutoClosePopups;
    fs::path go;
    const float side = std::min(170 * s, width * 0.27f);
    ImGui::BeginChild("folders", {side, height}, ImGuiChildFlags_Borders);
    if (ImGui::Selectable("Up one folder", false, flags)) go = folder.parent_path();
    if (ImGui::Selectable("Home", false, flags)) go = expand_home("~");
    if (opening && ImGui::Selectable("Built-in shots", false, flags)) go = LPT2D_SCENES_DIR;
    if (!app.doc.path.empty() && ImGui::Selectable("Shot folder", false, flags)) go = fs::path(app.doc.path).parent_path();
    ImGui::Separator();
    const auto entry = [&](const std::string& name, bool selected, ImGuiSelectableFlags options) {
        const auto label = file_caption(name, ImGui::GetContentRegionAvail().x);
        ImGui::PushID(name.c_str());
        const bool clicked = ImGui::Selectable(label.c_str(), selected, options);
        if (label != name) ImGui::SetItemTooltip("%s", name.c_str());
        ImGui::PopID();
        return clicked;
    };
    for (const auto& name : prompt.directories)
        if (entry(name + "/", false, flags)) go = folder / name;
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("files", {width - side - ImGui::GetStyle().ItemSpacing.x, height});
    bool accepted = false;
    if (opening) {
        accepted = pictures(app, folder, changed);
    } else {
        for (const auto& name : prompt.files) {
            const fs::path path = folder / name;
            if (entry(name, path == typed, flags | ImGuiSelectableFlags_AllowDoubleClick)) {
                prompt.text = path.string();
                prompt.error.clear();
                accepted = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            }
        }
    }
    ImGui::EndChild();
    if (!go.empty()) {
        prompt.text = (go / (opening || directory ? fs::path{} : typed.filename())).string();
        prompt.listed.clear();
    }
    return accepted;
}

// A typed path, a tile and a double-click in a file list all arrive here.
bool accept_file(App& app) {
    Prompt& prompt = app.prompt;
    const bool preset = prompt.kind == Prompt::SavePreset;
    std::string path = preset ? look_preset_path(prompt.text, &prompt.error) : expand_home(prompt.text);
    if (path.empty()) return false;
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        if (!prompt.browsing_shots()) prompt.error = "Choose a file name";
        return false;
    }
    if (prompt.kind == Prompt::Compare) return compare_with(app, path, &prompt.error);
    if (prompt.kind == Prompt::Open) return open_shot(app, path, &prompt.error);

    const bool exporting = prompt.kind == Prompt::Export;
    const bool version = prompt.kind == Prompt::Version;
    const char* extension = exporting ? ".png" : ".json";
    // An existing file confirmed by name must keep that exact name, even if it lacks an extension.
    if (prompt.replace.empty() && fs::path(path).extension() != extension) path += extension;
    if (built_in_shot(path)) {
        prompt.error = "Built-in shots are read-only. Choose another destination.";
        return false;
    }
    if (exporting && fs::is_symlink(path, ec)) {
        prompt.error = "Choose a PNG file that is not a symbolic link.";
        return false;
    }
    if (!version && prompt.replace.empty() && fs::exists(path, ec)) {
        if (!preset) prompt.text = path;
        prompt.replace = prompt.text;
        prompt.confirmed = file_stamp(path);
        prompt.error.clear();
        return false;
    }
    const Saving how = prompt.replace.empty() ? Saving(SaveMode::Create) : Saving(SaveMode::Replace, prompt.confirmed);
    if (how.mode == SaveMode::Replace && (!prompt.confirmed || file_stamp(path) != prompt.confirmed)) {
        prompt.replace.clear();
        prompt.error = "This file changed on disk. Check the destination and try again.";
        return false;
    }
    if (preset) return save_look_preset(app.doc.shot.look, prompt.text, &prompt.error, looks_directory(), how);
    if (exporting) {
        export_frame(app, path, how);
        return true;
    }
    return save_shot(app, version ? Saving(SaveMode::Version) : how, std::move(path));
}
