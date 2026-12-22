// What the editor can be told to do: one table of commands serves the menu
// bar, the keyboard and the shortcuts window.

#include "app.h"

#include "scenes.h"
#include "serialize.h"
#include "widgets.h"

#include <imgui.h>

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <variant>

namespace fs = std::filesystem;

const char* tool_name(Tool tool) {
    switch (tool) {
    case Tool::Select: return "Select";
    case Tool::Measure: return "Measure";
    case Tool::Circle: return "Circle";
    case Tool::Segment: return "Segment";
    case Tool::Arc: return "Arc";
    case Tool::Bezier: return "Bezier";
    case Tool::Polygon: return "Polygon";
    case Tool::Ellipse: return "Ellipse";
    case Tool::Path: return "Path";
    case Tool::PointLight: return "Point light";
    case Tool::SegmentLight: return "Segment light";
    case Tool::ProjectorLight: return "Projector";
    }
    return "";
}

// ─── Documents ──────────────────────────────────────────────────────────

namespace {

// A document replaces another: nothing of the view refers to the old one any more.
void show_document(App& app, Shot shot, std::string path) {
    app.doc.open(std::move(shot), std::move(path));
    app.selection.clear();
    app.editing_group.clear();
    app.visibility = {};
    app.pointer = {};
    app.tool = Tool::Select;
    app.material.clear();
    app.frame = 0;
    app.preview.release_held();
    app.options.show_held = false;
    app.fit_pending = true;
}

} // namespace

void new_shot(App& app) {
    // An empty room: mirror walls around the default frame, to be lit.
    Shot shot;
    shot.name = "untitled";
    const float half_width = 1.0f;
    shot.camera.bounds = Bounds{{-half_width, -half_width / shot.canvas.aspect()}, {half_width, half_width / shot.canvas.aspect()}};
    add_box_walls(shot.scene, half_width, half_width / shot.canvas.aspect(), material_named(shot.scene, "wall", mat_mirror(0.95f, 0.1f)));
    show_document(app, std::move(shot), {});
}

bool open_shot(App& app, const std::string& name_or_path, std::string* error) {
    for (const BuiltinScene& entry : get_builtin_scenes())
        if (entry.name == name_or_path) return open_shot(app, entry.path, error);
    std::string why;
    auto shot = try_load_shot_json(name_or_path, &why);
    if (!shot) {
        if (error) *error = why.empty() ? "Cannot open " + name_or_path : why;
        return false;
    }
    show_document(app, std::move(*shot), name_or_path);
    return true;
}

bool save_shot_as(App& app, const std::string& path, std::string* error) {
    std::string why;
    if (!app.doc.save(path, &why)) {
        if (error) *error = why;
        say(app, why);
        return false;
    }
    say(app, "Saved " + path);
    return true;
}

void save_shot(App& app) {
    if (app.doc.path.empty())
        app.prompt = {Prompt::SaveAs, app.doc.shot.name.empty() ? "shot.json" : app.doc.shot.name + ".json", {}, {}, false};
    else
        save_shot_as(app, app.doc.path);
}

std::string default_export_path(const App& app) {
    if (!app.doc.path.empty()) return fs::path(app.doc.path).replace_extension(".png").string();
    return (app.doc.shot.name.empty() ? std::string("shot") : app.doc.shot.name) + ".png";
}

void export_frame(App& app, const std::string& path) {
    app.export_path = path;
    app.preview.render_final(app.doc.shot, app.frame);
}

void unless_modified(App& app, std::function<void()> action) {
    if (!app.doc.modified())
        action();
    else
        app.prompt = {Prompt::Discard, {}, {}, std::move(action), false};
}

// ─── Editing ────────────────────────────────────────────────────────────

void undo(App& app) {
    if (!app.doc.undo()) say(app, "Nothing to undo");
}

void redo(App& app) {
    if (!app.doc.redo()) say(app, "Nothing to redo");
}

void delete_selection(App& app) {
    remove_objects(app.scene(), app.selection);
    app.selection.clear();
}

void duplicate_selection(App& app) {
    if (app.selection.empty()) return;
    const float step = 20.0f / app.view.camera.zoom;
    app.selection = duplicate_objects(app.scene(), app.selection, {step, -step});
}

void copy_selection(App& app) {
    if (!app.selection.empty()) app.clipboard = copy_objects(app.scene(), app.selection);
}

void cut_selection(App& app) {
    copy_selection(app);
    delete_selection(app);
}

void paste(App& app) {
    if (app.clipboard.empty()) return;
    // Under the pointer if it is over the viewport, otherwise in the middle of it.
    const Vec2 pointer = vec(ImGui::GetMousePos());
    const Vec2 at = app.view.contains(pointer) ? app.view.to_world(pointer) : app.view.camera.center;
    app.editing_group.clear(); // what is pasted is at top level
    app.selection = paste_objects(app.scene(), app.clipboard, snapped(app, at));
}

void select_all(App& app) {
    app.selection.clear();
    for_each_placed(app.scene(),
        [&](const ObjectRef& object, const Shape&) {
            if (const ObjectRef ref = selectable(object, app.editing_group); ref && app.visibility.shows(ref.id)) app.selection.add(ref);
        },
        [&](const ObjectRef& object, const Light&) {
            if (const ObjectRef ref = selectable(object, app.editing_group); ref && app.visibility.shows(ref.id)) app.selection.add(ref);
        });
}

void group_selection(App& app) {
    if (const auto group = group_objects(app.scene(), app.selection))
        app.selection.set(*group);
    else
        say(app, "Select two or more ungrouped objects to group");
}

void ungroup_selection(App& app) {
    const Selection freed = ungroup_objects(app.scene(), app.selection);
    if (freed.empty()) {
        say(app, "Select a group to ungroup");
        return;
    }
    app.editing_group.clear();
    app.selection = freed;
}

void toggle_hidden(App& app) {
    for (const ObjectRef& ref : app.selection.items) app.visibility.toggle(ref.id);
    app.selection.clear(); // what is hidden cannot be seen selected
}

void next_material(App& app, int step) {
    const MaterialMap& library = app.scene().materials;
    if (library.empty()) return;
    for (const ObjectRef& ref : app.selection.items)
        if (Shape* shape = shape_at(app.scene(), ref)) {
            auto it = library.find(shape_material_id(*shape));
            if (it == library.end()) it = library.begin();
            else if (step > 0) it = std::next(it) == library.end() ? library.begin() : std::next(it);
            else it = it == library.begin() ? std::prev(library.end()) : std::prev(it);
            shape_material_id(*shape) = it->first;
        }
}

std::string current_material(App& app) {
    if (!find_material(app.scene(), app.material))
        app.material = app.scene().materials.empty()
            ? material_named(app.scene(), "glass", mat_glass(1.5f, 20000.0f, 0.3f))
            : app.scene().materials.begin()->first;
    return app.material;
}

void set_tool(App& app, Tool tool) {
    app.tool = tool;
    app.pointer.action = Pointer::Idle;
    app.pointer.points.clear();
}

void fit_scene(App& app) { app.view.fit(scene_bounds(app.scene())); }

void fit_selection(App& app) {
    if (const auto box = selection_bounds(app.scene(), app.selection)) {
        // A lone point has no size to fit: keep the zoom and centre on it.
        if (box->min == box->max) app.view.camera.center = box->min;
        else app.view.fit(*box, 0.6f);
    } else {
        fit_scene(app);
    }
}

void fit_frame(App& app) { app.view.fit(frame_bounds(app.doc.shot)); }

// ─── The table ──────────────────────────────────────────────────────────

namespace {

struct Command {
    const char* menu; // the menu it is listed in; nullptr for keyboard only
    const char* name;
    const char* keys;
    ImGuiKeyChord chord;
    void (*run)(App&);
    bool (*enabled)(const App&) = nullptr;
    bool (*checked)(const App&) = nullptr;
    bool separator = false; // a separator comes before it
};

bool has_selection(const App& app) { return !app.selection.empty(); }

template <bool ViewOptions::* Option>
void toggle(App& app) { app.options.*Option = !(app.options.*Option); }
template <bool ViewOptions::* Option>
bool is_on(const App& app) { return app.options.*Option; }
template <Tool T>
void use_tool(App& app) { set_tool(app, T); }
template <Tool T>
bool tool_is(const App& app) { return app.tool == T; }
template <PanelTab T>
void show_tab(App& app) {
    app.tab = T;
    app.switch_tab = true;
    app.options.panel = true;
}

constexpr ImGuiKeyChord Ctrl = ImGuiMod_Ctrl, Shift = ImGuiMod_Shift, Alt = ImGuiMod_Alt;

const Command kCommands[] = {
    {"File", "New", "Ctrl+N", Ctrl | ImGuiKey_N, [](App& app) { unless_modified(app, [&app] { new_shot(app); }); }},
    {"File", "Open...", "Ctrl+O", Ctrl | ImGuiKey_O,
     [](App& app) { unless_modified(app, [&app] { app.prompt = {Prompt::Open, app.doc.path, {}, {}, false}; }); }},
    {"File", "Save", "Ctrl+S", Ctrl | ImGuiKey_S, save_shot, nullptr, nullptr, true},
    {"File", "Save As...", "Ctrl+Shift+S", Ctrl | Shift | ImGuiKey_S,
     [](App& app) { app.prompt = {Prompt::SaveAs, app.doc.path.empty() ? app.doc.shot.name + ".json" : app.doc.path, {}, {}, false}; }},
    {"File", "Export PNG...", "Ctrl+E", Ctrl | ImGuiKey_E,
     [](App& app) { app.prompt = {Prompt::Export, default_export_path(app), {}, {}, false}; }, nullptr, nullptr, true},
    {"File", "Quit", "Ctrl+Q", Ctrl | ImGuiKey_Q, [](App& app) { unless_modified(app, [&app] { app.quit = true; }); }, nullptr, nullptr, true},

    {"Edit", "Undo", "Ctrl+Z", Ctrl | ImGuiKey_Z, undo, [](const App& app) { return app.doc.can_undo(); }},
    {"Edit", "Redo", "Ctrl+Shift+Z", Ctrl | Shift | ImGuiKey_Z, redo, [](const App& app) { return app.doc.can_redo(); }},
    {nullptr, "Redo", "Ctrl+Y", Ctrl | ImGuiKey_Y, redo},
    {"Edit", "Cut", "Ctrl+X", Ctrl | ImGuiKey_X, cut_selection, has_selection, nullptr, true},
    {"Edit", "Copy", "Ctrl+C", Ctrl | ImGuiKey_C, copy_selection, has_selection},
    {"Edit", "Paste", "Ctrl+V", Ctrl | ImGuiKey_V, paste, [](const App& app) { return !app.clipboard.empty(); }},
    {"Edit", "Duplicate", "Ctrl+D", Ctrl | ImGuiKey_D, duplicate_selection, has_selection},
    {"Edit", "Delete", "Del", ImGuiKey_Delete, delete_selection, has_selection},
    {nullptr, "Delete", "Backspace", ImGuiKey_Backspace, delete_selection},
    {"Edit", "Select All", "Ctrl+A", Ctrl | ImGuiKey_A, select_all, nullptr, nullptr, true},
    {"Edit", "Group", "Ctrl+G", Ctrl | ImGuiKey_G, group_selection, has_selection},
    {"Edit", "Ungroup", "Ctrl+Shift+G", Ctrl | Shift | ImGuiKey_G, ungroup_selection, has_selection},
    {"Edit", "Move", "G", ImGuiKey_G, [](App& app) { start_transform(app, Gesture::Move); }, has_selection, nullptr, true},
    {"Edit", "Rotate", "R", ImGuiKey_R, [](App& app) { start_transform(app, Gesture::Rotate); }, has_selection},
    {"Edit", "Scale", "S", ImGuiKey_S, [](App& app) { start_transform(app, Gesture::Scale); }, has_selection},
    {"Edit", "Next Material", "N", ImGuiKey_N, [](App& app) { next_material(app, 1); }, has_selection, nullptr, true},
    {"Edit", "Previous Material", "Shift+N", Shift | ImGuiKey_N, [](App& app) { next_material(app, -1); }, has_selection},

    {"View", "Fit Scene", "Home", ImGuiKey_Home, fit_scene},
    {"View", "Fit Selection", "F", ImGuiKey_F, fit_selection},
    {"View", "Fit Frame", "0", ImGuiKey_0, fit_frame},
    {nullptr, "Fit Frame", "Keypad 0", ImGuiKey_Keypad0, fit_frame},
    {"View", "Outlines", "V", ImGuiKey_V, toggle<&ViewOptions::outlines>, nullptr, is_on<&ViewOptions::outlines>, true},
    {"View", "Frame", "C", ImGuiKey_C, toggle<&ViewOptions::frame>, nullptr, is_on<&ViewOptions::frame>},
    {"View", "Grid", "Ctrl+'", Ctrl | ImGuiKey_Apostrophe, toggle<&ViewOptions::grid>, nullptr, is_on<&ViewOptions::grid>},
    {"View", "Snap to Grid", "Ctrl+Shift+'", Ctrl | Shift | ImGuiKey_Apostrophe, toggle<&ViewOptions::snap_to_grid>, nullptr,
     is_on<&ViewOptions::snap_to_grid>},
    {"View", "Snap to Objects", "", 0, toggle<&ViewOptions::snap_to_objects>, nullptr, is_on<&ViewOptions::snap_to_objects>},
    {"View", "Hide / Show Selected", "H", ImGuiKey_H, toggle_hidden, has_selection, nullptr, true},
    {"View", "Show All", "Alt+H", Alt | ImGuiKey_H, [](App& app) { app.visibility = {}; },
     [](const App& app) { return app.visibility.filters(); }},
    {"View", "Pause Preview", "Space", ImGuiKey_Space, [](App& app) { app.options.preview.paused = !app.options.preview.paused; }, nullptr,
     [](const App& app) { return app.options.preview.paused; }, true},
    {"View", "Hold Image for Comparison", "Ctrl+H", Ctrl | ImGuiKey_H,
     [](App& app) {
         app.preview.hold();
         say(app, "Image held; ` switches between it and the current one");
     }},
    {"View", "Show Held Image", "`", ImGuiKey_GraveAccent, toggle<&ViewOptions::show_held>,
     [](const App& app) { return app.preview.held_texture() != 0; }, is_on<&ViewOptions::show_held>},
    {"View", "Side Panel", "Tab", ImGuiKey_Tab, toggle<&ViewOptions::panel>, nullptr, is_on<&ViewOptions::panel>, true},
    {"View", "Statistics", "F2", ImGuiKey_F2, toggle<&ViewOptions::stats>, nullptr, is_on<&ViewOptions::stats>},
    {"View", "Shortcuts", "F1", ImGuiKey_F1, toggle<&ViewOptions::shortcuts>, nullptr, is_on<&ViewOptions::shortcuts>},
    {nullptr, "Scene tab", "1", ImGuiKey_1, show_tab<PanelTab::Scene>},
    {nullptr, "Shot tab", "2", ImGuiKey_2, show_tab<PanelTab::Shot>},
    {nullptr, "Look tab", "3", ImGuiKey_3, show_tab<PanelTab::Look>},
    {nullptr, "Exposure down", "[", ImGuiKey_LeftBracket, [](App& app) { app.doc.shot.look.exposure -= 0.5f; }},
    {nullptr, "Exposure up", "]", ImGuiKey_RightBracket, [](App& app) { app.doc.shot.look.exposure += 0.5f; }},

    {"Tool", "Select", "Q", ImGuiKey_Q, use_tool<Tool::Select>, nullptr, tool_is<Tool::Select>},
    {"Tool", "Measure", "M", ImGuiKey_M, use_tool<Tool::Measure>, nullptr, tool_is<Tool::Measure>},
    {"Tool", "Circle", "", 0, use_tool<Tool::Circle>, nullptr, tool_is<Tool::Circle>, true},
    {"Tool", "Ellipse", "", 0, use_tool<Tool::Ellipse>, nullptr, tool_is<Tool::Ellipse>},
    {"Tool", "Polygon", "", 0, use_tool<Tool::Polygon>, nullptr, tool_is<Tool::Polygon>},
    {"Tool", "Segment", "", 0, use_tool<Tool::Segment>, nullptr, tool_is<Tool::Segment>},
    {"Tool", "Arc", "", 0, use_tool<Tool::Arc>, nullptr, tool_is<Tool::Arc>},
    {"Tool", "Bezier", "", 0, use_tool<Tool::Bezier>, nullptr, tool_is<Tool::Bezier>},
    {"Tool", "Path", "", 0, use_tool<Tool::Path>, nullptr, tool_is<Tool::Path>},
    {"Tool", "Point Light", "", 0, use_tool<Tool::PointLight>, nullptr, tool_is<Tool::PointLight>, true},
    {"Tool", "Segment Light", "", 0, use_tool<Tool::SegmentLight>, nullptr, tool_is<Tool::SegmentLight>},
    {"Tool", "Projector", "", 0, use_tool<Tool::ProjectorLight>, nullptr, tool_is<Tool::ProjectorLight>},
};

void draw_menu(App& app, const char* menu) {
    for (const Command& c : kCommands) {
        if (!c.menu || std::string_view(c.menu) != menu) continue;
        if (c.separator) ImGui::Separator();
        const bool enabled = !c.enabled || c.enabled(app);
        if (ImGui::MenuItem(c.name, c.keys, c.checked && c.checked(app), enabled)) c.run(app);
    }
}

} // namespace

void draw_menu_bar(App& app) {
    if (!ImGui::BeginMainMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::BeginMenu("Open Built-in")) {
            for (const BuiltinScene& entry : get_builtin_scenes())
                if (ImGui::MenuItem(entry.name.c_str())) {
                    const std::string path = entry.path;
                    unless_modified(app, [&app, path] {
                        std::string error;
                        if (!open_shot(app, path, &error)) say(app, error);
                    });
                }
            ImGui::EndMenu();
        }
        draw_menu(app, "File");
        ImGui::EndMenu();
    }
    for (const char* menu : {"Edit", "View", "Tool"})
        if (ImGui::BeginMenu(menu)) {
            draw_menu(app, menu);
            ImGui::EndMenu();
        }
    ImGui::EndMainMenuBar();
}

void handle_shortcuts(App& app) {
    const ImGuiIO& io = ImGui::GetIO();
    // Keys go to a text field being typed in, to a question being asked, and to a transform under way (viewport.cpp).
    if (io.WantTextInput || app.prompt.kind != Prompt::None || app.preview.rendering_final()) return;
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return; // a menu or a combo has them
    if (app.pointer.action == Pointer::Transform) return;

    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        // Escape backs out one step: of what is being drawn, of the tool, of the group, of the selection.
        if (app.pointer.action != Pointer::Idle) return; // the viewport abandons the gesture
        if (app.tool != Tool::Select) set_tool(app, Tool::Select);
        else if (!app.selection.empty()) app.selection.clear();
        else app.editing_group.clear();
        return;
    }
    for (const Command& c : kCommands)
        if (c.chord && ImGui::IsKeyChordPressed(c.chord)) {
            // Backspace and Enter belong to the object being placed.
            if (app.pointer.action == Pointer::Place && c.chord == ImGuiKey_Backspace) continue;
            if (!c.enabled || c.enabled(app)) c.run(app);
            return;
        }
}

void draw_shortcuts_window(App& app) {
    if (!app.options.shortcuts) return;
    ImGui::SetNextWindowSize({520 * app.dpi, 600 * app.dpi}, ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Shortcuts", &app.options.shortcuts)) {
        const auto row = [](const char* keys, const char* what) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(keys);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(what);
        };
        if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
            for (const Command& c : kCommands)
                if (c.chord) row(c.keys, c.name);
            row("Esc", "Abandon the gesture; then leave the tool, the selection, the group");
            ImGui::EndTable();
        }
        section("Pointer");
        if (ImGui::BeginTable("pointer", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
            row("Wheel", "Zoom about the pointer");
            row("Middle or right drag", "Pan");
            row("Click", "Select; with Shift or Ctrl, add to or remove from the selection");
            row("Drag an object", "Move the selection");
            row("Drag empty space", "Select what the rectangle touches");
            row("Double click a group", "Edit its members; double click empty space to leave");
            row("Drag a handle", "Reshape the selected object, or the frame");
            row("During G / R / S", "X or Y: along one axis.  Shift: in steps.  Digits: type the value.");
            row("", "Click or Enter: accept.  Esc or right click: abandon.");
            row("Placing a polygon or path", "Click: add a point.  Enter or double click: finish.  Backspace: remove the last.");
            row("Placing anything else", "Drag from its centre or first end. Hold Shift to keep the tool.");
            ImGui::EndTable();
        }
    }
    ImGui::End();
}
