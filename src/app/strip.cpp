// The versions beside the open shot, and the controls for looking at two of them.
#include "app.h"
#include "widgets.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace fs = std::filesystem;

namespace {

void set_paired(App& app, bool paired) {
    app.comparison.view.side_by_side(paired, app.free_view ? app.view.size : app.frame_area,
                                     app.free_view ? app.view.size.x / app.view.size.y : app.doc.shot.canvas.aspect());
}

void compare(App& app, const fs::path& file) {
    std::string error;
    if (!compare_with(app, file, &error)) say(app, error, true);
}

void version_menu(App& app, const fs::path& file) {
    if (!ImGui::BeginPopupContextItem()) return;
    if (ImGui::IsKeyReleased(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    const bool current = file == app.doc.path;
    ImGui::TextDisabled("%s", file.filename().c_str());
    ImGui::Separator();
    if (app.comparison.path == file) {
        if (ImGui::MenuItem("End Comparison", "Esc")) end_comparison(app);
    } else if (ImGui::MenuItem(current ? "Compare with Last Saved" : "Compare with This")) {
        if (current) compare_last_saved(app);
        else compare(app, file);
    }
    if (can_rename_version(app.doc, file)) {
        ImGui::Separator();
        const bool rename = ImGui::MenuItem("Rename...");
        if (rename || (can_trash_version(app.doc, file) && ImGui::MenuItem("Move to Trash..."))) {
            const auto stamp = file_stamp(file);
            if (!stamp) say(app, "Cannot read " + file.string(), true);
            else {
                ask(app, rename ? Prompt::Rename : Prompt::Trash, file.stem());
                app.prompt.version_file = file;
                app.prompt.confirmed = stamp;
            }
        }
    }
    ImGui::EndPopup();
}

void tile(App& app, const fs::path& file, ImVec2 size) {
    const float s = app.dpi;
    const bool current = file == app.doc.path;
    const bool dirty = current && app.doc.modified();
    const bool other = app.comparison.path == file;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("version", size);
    if (!ImGui::IsItemVisible()) return;
    const bool hot = ImGui::IsItemHovered();
    ImDrawList& draw = *ImGui::GetWindowDrawList();
    const ImVec2 end{pos.x + size.x, pos.y + size.y};
    const float caption = ImGui::GetTextLineHeight() + 4 * s;
    const float w = size.x - 6 * s;
    const ImU32 accent = current ? color::active : other ? ImGui::GetColorU32(color::guide_text) : color::hovered;
    draw.AddRectFilled(pos, end, ImGui::GetColorU32(hot ? ImGuiCol_ButtonHovered : current ? ImGuiCol_HeaderActive : ImGuiCol_FrameBg), 4 * s);
    const Bounds rect{{pos.x + 3 * s, pos.y + 3 * s}, {end.x - 3 * s, end.y - caption}};
    draw.AddRectFilled(im(rect.min), im(rect.max), IM_COL32(11, 12, 16, 255));
    const Thumbnails::Tile* picture = nullptr;
    if (current && !app.free_view && !app.render_failed) app.strip.live = rect;
    else picture = draw_file_thumbnail(app, file, rect);
    if (current || other || hot) draw.AddRect(pos, end, accent, 4 * s, 0, 2 * s);
    const auto stem = file.stem().string();
    const auto base = version_of(file).stem;
    const std::string label = file_caption((stem == base ? "Original" : stem.substr(base.size() + 1)) +
                                           std::string(dirty ? " *" : ""), w);
    draw.AddText({pos.x + (size.x - ImGui::CalcTextSize(label.c_str()).x) / 2, end.y - caption + s},
                 current || other ? accent : ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
    if (hot) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetItemTooltip("%s%s\nRight-click to compare or manage%s%s", file.filename().c_str(),
                              dirty ? " (unsaved changes)" : current ? " (open)" : "",
                              picture && !picture->error.empty() ? "\n" : "", picture ? picture->error.c_str() : "");
    }
    version_menu(app, file);
    if (clicked && !current) {
        std::string error;
        if (!open_shot(app, file, &error)) say(app, error, true);
    }
}

} // namespace

void toggle_strip(App& app) {
    app.strip.enabled = !app.strip.enabled;
    app.strip.reveal = true;
    std::string error;
    if (!remember_strip(app.strip.enabled, error)) say(app, error, true);
}

void draw_strip(App& app) {
    auto& strip = app.strip;
    strip.live.reset();
    if (strip.listed != app.doc.path || ImGui::GetTime() >= strip.refresh_at) {
        strip.reveal |= strip.listed != app.doc.path;
        strip.listed = app.doc.path;
        strip.files = shot_versions(app.doc.path);
        strip.refresh_at = ImGui::GetTime() + 2.0;
    }
    if (!strip.enabled || strip.files.size() < 2) return;
    const float s = app.dpi;
    const ImVec2 size{90 * s, 50 * s + ImGui::GetTextLineHeight()};
    const float pad = 5 * s, gap = 7 * s;
    const float content = (float)strip.files.size() * (size.x + gap) + 42 * s;
    const bool scroll = content + 2 * pad > app.view.size.x;
    const float height = std::ceil(size.y + 2 * pad + (scroll ? ImGui::GetStyle().ScrollbarSize : 0));
    if (app.view.size.y <= height * 2) return;
    app.view.size.y -= height;
    ImGui::SetNextWindowPos({app.view.origin.x, app.view.origin.y + app.view.size.y});
    ImGui::SetNextWindowSize({app.view.size.x, height});
    ImGui::SetNextWindowContentSize({content, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {pad, pad});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {gap, 0});
    ImGui::Begin("versions", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                      ImGuiWindowFlags_HorizontalScrollbar);
    if (scroll && ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel)
        ImGui::SetScrollX(ImGui::GetScrollX() - ImGui::GetIO().MouseWheel * (size.x + gap));
    if (!scroll) ImGui::SetCursorPosX(std::floor((app.view.size.x - content) / 2));
    ImGui::BeginDisabled(app.pointer.action != Pointer::Idle || app.preview.rendering_final());
    for (const auto& file : strip.files) {
        ImGui::PushID(file.c_str());
        tile(app, file, size);
        if (scroll && strip.reveal && file == app.doc.path) ImGui::SetScrollHereX();
        ImGui::PopID();
        ImGui::SameLine();
    }
    strip.reveal = false;
    if (ImGui::Button("##new_version", {42 * s, size.y})) save_shot(app, SaveMode::Version);
    const ImVec2 center = im((vec(ImGui::GetItemRectMin()) + vec(ImGui::GetItemRectMax())) * 0.5f);
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    ImGui::GetWindowDrawList()->AddLine({center.x - 7 * s, center.y}, {center.x + 7 * s, center.y}, ink, 2 * s);
    ImGui::GetWindowDrawList()->AddLine({center.x, center.y - 7 * s}, {center.x, center.y + 7 * s}, ink, 2 * s);
    ImGui::SetItemTooltip("Save New Version   Ctrl+Alt+S");
    ImGui::EndDisabled();
    ImGui::End();
    ImGui::PopStyleVar(2);
}

// Append to the strip after Preview::update, which can replace the texture on resize.
void draw_live_tile(const App& app) {
    if (!app.strip.live || app.doc.path != app.strip.listed || !app.preview.texture() || app.render_failed) return;
    ImGui::Begin("versions");
    draw_thumbnail(*app.strip.live, app.preview.texture(), app.preview.width(), app.preview.height());
    ImGui::End();
}

bool version_prompt(App& app, bool& cancel) {
    Prompt& prompt = app.prompt;
    const fs::path& file = prompt.version_file;
    const bool rename = prompt.kind == Prompt::Rename;
    bool accept = false;
    ImGui::PushTextWrapPos(440 * app.dpi);
    ImGui::Text("%s", file.c_str());
    if (rename) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(370 * app.dpi);
        accept = input_text("##name", prompt.text, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        if (ImGui::IsItemEdited()) prompt.error.clear();
        ImGui::TextDisabled("Keep the same base name and _vNNN suffix pattern to stay in this strip.");
    }
    ImGui::PopTextWrapPos();
    accept |= ImGui::Button(rename ? "Rename" : "Move to Trash");
    ImGui::SameLine();
    cancel |= ImGui::Button("Cancel");
    if (cancel || !accept) return false;
    if (!prompt.confirmed || file_stamp(file) != prompt.confirmed) {
        prompt.error = "This file changed on disk. Cancel and choose the version again.";
        return false;
    }
    const bool done = rename ? rename_version(app.doc, file, prompt.text, prompt.error)
                             : trash_version(app.doc, file, prompt.error);
    if (!done) return false;
    if (app.comparison.path == file) end_comparison(app);
    app.strip.refresh_at = 0;
    say(app, std::string(rename ? "Renamed " : "Moved to trash: ") + file.filename().string());
    return true;
}

void draw_compare_menu(App& app) {
    auto& comparison = app.comparison;
    if (comparison.active()) {
        if (ImGui::Button("End Compare")) end_comparison(app);
        ImGui::SetItemTooltip("End comparison   Esc");
        bool paired = comparison.view.paired;
        if (ImGui::RadioButton("Wipe", !paired)) paired = false;
        if (ImGui::RadioButton("Side by side", paired)) paired = true;
        set_paired(app, paired);
        ImGui::TextDisabled("Hold ` for reference");
        return;
    }
    ImGui::BeginDisabled(app.pointer.action != Pointer::Idle || app.preview.rendering_final());
    if (ImGui::Button("Compare")) ImGui::OpenPopup("compare");
    ImGui::SetItemTooltip("Compare with the last save, a version or another shot");
    if (ImGui::BeginPopup("compare")) {
        if (ImGui::IsKeyReleased(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        if (ImGui::MenuItem("Last Saved", nullptr, false, !app.doc.path.empty())) compare_last_saved(app);
        if (app.strip.files.size() > 1) {
            ImGui::Separator();
            for (const auto& file : app.strip.files) {
                if (file == app.doc.path) continue;
                ImGui::PushID(file.c_str());
                if (ImGui::MenuItem(file_caption(file.filename(), 350 * app.dpi).c_str())) compare(app, file);
                ImGui::PopID();
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Another Shot..."))
            ask(app, Prompt::Compare, app.doc.path.empty() ? std::string(LPT2D_SCENES_DIR) + "/" : app.doc.path);
        ImGui::EndPopup();
    }
    ImGui::EndDisabled();
}

bool reference_only() {
    return !ImGui::GetIO().WantTextInput && ImGui::IsKeyDown(ImGuiKey_GraveAccent);
}

void update_comparison(App& app) {
    auto& comparison = app.comparison;
    auto& view = comparison.view;
    const ImGuiIO& io = ImGui::GetIO();
    const bool over = !io.WantCaptureMouse && app.view.contains(vec(io.MousePos));
    const Vec2 at = vec(io.MousePos) - app.view.origin;
    const Vec2 size = app.view.size;
    const bool single = !app.reference.texture() || reference_only();
    const bool divider = !single && !view.paired && std::abs(at.x - view.split * size.x) < 14 * app.dpi;
    // Backtick temporarily fills the window. Apply motion in the pane that is
    // actually on screen, then keep the corresponding pan in side-by-side units.
    const bool full = single && view.paired && ((over && io.MouseWheel) || comparison.panning);
    if (full) set_paired(app, false);
    if (over && io.MouseWheel) view.zoom_about(at, size, std::pow(1.15f, io.MouseWheel));
    if (over && ImGui::IsMouseClicked(0) && divider) comparison.wiping = true;
    comparison.wiping &= ImGui::IsMouseDown(0);
    if (comparison.wiping) view.split = std::clamp(at.x / size.x, 0.01f, 0.99f);
    if (comparison.panning) {
        comparison.panning = ImGui::IsMouseDown(0) || ImGui::IsMouseDown(1) || ImGui::IsMouseDown(2);
        if (comparison.panning) view.pan = view.pan + vec(io.MouseDelta);
    } else if (over && (ImGui::IsMouseClicked(1) || ImGui::IsMouseClicked(2) || (ImGui::IsMouseClicked(0) && !divider))) {
        comparison.panning = true;
    }
    if (full) set_paired(app, true);
    if (comparison.wiping || (over && divider)) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    else if (comparison.panning) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
}
