// What the editor can be told to do: one table of commands serves the menu
// bar, the keyboard and the shortcuts window.

#include "app.h"

#include "scenes.h"
#include "serialize.h"
#include "widgets.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <utility>
#include <variant>

namespace fs = std::filesystem;

namespace {

struct ToolInfo {
    const char* name;
    const char* keys;
    const char* hint;
};

// In the order of Tool.
const ToolInfo kTools[kToolCount] = {
    {"Select", "Q", "Click to select, drag to move or reshape; drag empty space to select what it touches"},
    {"Erase", "X", "Click an object, or drag across several, to delete them"},
    {"Measure", "M", "Drag to measure a distance and an angle"},
    {"Circle", "", "Drag from its centre"},
    {"Ellipse", "", "Drag from its centre to a corner of its box"},
    {"Segment", "", "Drag from one end to the other"},
    {"Arc", "", "Drag from its centre; it bulges towards the pointer"},
    {"Path", "", "Click its corners, and drag at one for the outline to curve past it. Click the first to close it; "
                 "Enter or a double click leaves it open. Backspace takes one back"},
    {"Point light", "", "Click where it goes"},
    {"Segment light", "", "Drag from one end to the other"},
    {"Neon", "", "Click along its line, and drag at a point for the line to curve past it. Enter or a double click ends it; "
                 "click the first point to make a ring. Backspace takes one back"},
    {"Projector", "", "Drag from where it stands towards where it points"},
};

} // namespace

const char* tool_name(Tool tool) { return kTools[(int)tool].name; }
const char* tool_keys(Tool tool) { return kTools[(int)tool].keys; }
const char* tool_hint(Tool tool) { return kTools[(int)tool].hint; }

// ─── Documents ──────────────────────────────────────────────────────────

namespace {

// What a first shape is made of: it shows the light.
std::string first_glass(Scene& scene) { return material_named(scene, "glass", mat_glass(1.56f, 0.038f, 0.3f)); }

// A document replaces another: nothing of the view refers to the old one any more.
void show_document(App& app, Shot shot, std::string path) {
    app.doc.open(std::move(shot), std::move(path));
    app.selection.clear();
    app.editing_group.clear();
    app.visibility = {};
    app.pointer = {};
    app.tool = Tool::Select;
    app.material.clear();
    app.inspected_material.clear();
    app.frame = 0;
    app.comparison = {};
    app.reference.clear();
    app.free_view = false;
    app.free_camera.reset();
    app.shares.clear();
    app.options.preview.tried_look.reset();
}

} // namespace

void new_shot(App& app) {
    // An empty room: mirror walls around the default frame, to be lit.
    Shot shot;
    shot.name = "untitled";
    const float half_width = 1.0f;
    shot.camera.bounds = Bounds{{-half_width, -half_width / shot.canvas.aspect()}, {half_width, half_width / shot.canvas.aspect()}};
    add_box_walls(shot.scene, half_width, half_width / shot.canvas.aspect(), material_named(shot.scene, "wall", mat_mirror(0.95f, 0.1f)));
    const std::string glass = first_glass(shot.scene);
    show_document(app, std::move(shot), {});
    app.material = glass; // not the walls'
}

std::string shot_name(const App& app) {
    if (!app.doc.path.empty()) return fs::path(app.doc.path).filename().string();
    return app.doc.shot.name.empty() ? "untitled" : app.doc.shot.name;
}

void end_comparison(App& app) {
    app.comparison = {};
    if (!app.reference.complete()) app.reference.clear();
}

namespace {

std::optional<Shot> read_shot(const std::string& name_or_path, fs::path& path, std::string* error) {
    for (const BuiltinScene& entry : get_builtin_scenes())
        if (entry.name == name_or_path) return read_shot(entry.path, path, error);
    std::error_code ec;
    path = fs::absolute(expand_home(name_or_path), ec);
    if (!ec && !path.has_extension() && !fs::exists(path, ec)) path += ".json";
    if (ec || !fs::is_regular_file(path, ec)) {
        if (error) *error = "Cannot open " + name_or_path;
        return {};
    }
    std::string why;
    try {
        if (auto shot = try_load_shot_json(path, &why)) return shot;
    } catch (const std::ios_base::failure& e) {
        why = e.what();
    }
    if (error) *error = path.filename().string() + ": " + why;
    return {};
}

// Whether the file does not say what was opened or last saved. A shot in memory can hold more than a file
// says, as what a material keeps of another kind: what they are written as is compared.
bool changed_on_disk(const App& app) {
    std::error_code ec;
    if (!fs::exists(app.doc.path, ec)) return false;
    const auto there = try_load_shot_json(app.doc.path);
    return !there || shot_to_json(*there) != shot_to_json(app.doc.last_saved());
}

} // namespace

void compare_last_saved(App& app) {
    if (app.doc.path.empty() || app.pointer.action != Pointer::Idle || app.preview.rendering_final()) return;
    app.reference.select(app.doc.last_saved());
    app.comparison.path = app.doc.path;
    app.comparison.last_saved = true;
}

bool compare_with(App& app, const std::string& name_or_path, std::string* error) {
    if (app.pointer.action != Pointer::Idle || app.preview.rendering_final()) return false;
    fs::path path;
    auto shot = read_shot(name_or_path, path, error);
    if (!shot) return false;
    app.reference.select(std::move(*shot));
    app.comparison.path = path;
    app.comparison.last_saved = false;
    return true;
}

bool open_shot(App& app, const std::string& name_or_path, std::string* error) {
    fs::path path;
    auto shot = read_shot(name_or_path, path, error);
    if (!shot) return false;
    if (!app.doc.modified()) {
        show_document(app, std::move(*shot), path);
        return true;
    }
    unless_modified(app, "opening " + path.filename().string(), [&app, path] {
        // The user may just have saved over the very file they chose to open.
        std::error_code ignored;
        if (!app.doc.modified() && fs::equivalent(path, app.doc.path, ignored)) return;
        // The file can also change or disappear while the question is open.
        fs::path from;
        std::string why;
        if (auto loaded = read_shot(path, from, &why)) show_document(app, std::move(*loaded), from);
        else say(app, why, true);
    });
    return true;
}

std::string expand_home(std::string path) {
    if (const char* home = std::getenv("HOME"); home && *home && (path == "~" || path.starts_with("~/"))) path.replace(0, 1, home);
    return path;
}

bool save_shot(App& app, Saving how, std::string path) {
    Prompt& prompt = app.prompt;
    std::error_code ec;
    const bool version = how.mode == SaveMode::Version;
    const bool current = path.empty();
    if (current) {
        path = app.doc.path;
        if (path.empty() || (!version && built_in_shot(path))) {
            auto then = std::move(prompt.then);
            ask(app, version ? Prompt::Version : Prompt::SaveAs, app.doc.suggested_path());
            prompt.then = std::move(then);
            return false;
        }
        // The unsaved question explicitly offers replacement. A plain Ctrl+S still needs consent.
        if (how.mode == SaveMode::Create && fs::exists(path, ec)) {
            ask(app, Prompt::SaveAs, path);
            prompt.replace = path;
            prompt.confirmed = file_stamp(path);
            prompt.changed_on_disk = changed_on_disk(app);
            return false;
        }
        if (how.mode == SaveMode::Replace && prompt.kind == Prompt::Unsaved) {
            if (file_stamp(path) != prompt.confirmed) {
                prompt.error = "This file changed on disk. Save a new version or cancel.";
                return false;
            }
            how = prompt.confirmed ? Saving(SaveMode::Replace, prompt.confirmed) : Saving(SaveMode::Create);
        }
    } else {
        const fs::path absolute = fs::absolute(path, ec);
        if (ec) {
            prompt.error = "Cannot save " + path + ": " + ec.message();
            return false;
        }
        path = absolute.string();
    }

    std::string why;
    const bool saved = version && current ? app.doc.save_version(&why) : app.doc.save(path, &why, how);
    if (saved) {
        if (app.comparison.path == app.doc.path) end_comparison(app);
        say(app, "Saved " + app.doc.path);
    } else if (prompt.kind != Prompt::None) prompt.error = why;
    else say(app, why, true);
    return saved;
}

void export_frame(App& app, const std::string& path, const Saving& how) {
    if (try_render(app, "Export", [&] { app.preview.render_final(app.doc.shot, app.frame); }))
        app.pending_export = {path, how};
    else
        app.preview.cancel_final();
}

void unless_modified(App& app, std::string before, std::function<void()> action) {
    if (!app.doc.modified()) {
        action();
    } else {
        ask(app, Prompt::Unsaved, std::move(before));
        app.prompt.confirmed = file_stamp(app.doc.path);
        app.prompt.changed_on_disk = changed_on_disk(app);
        app.prompt.then = std::move(action);
    }
}

void ask(App& app, Prompt::Kind kind, std::string text) {
    app.prompt = {};
    app.prompt.kind = kind;
    app.prompt.text = std::move(text);
}

// ─── Editing ────────────────────────────────────────────────────────────

void undo(App& app) {
    say(app, !app.doc.undo() ? "Nothing to undo" : app.doc.can_undo() ? "Undone" : "Undone: the shot is as it was opened");
}

void redo(App& app) {
    say(app, app.doc.redo() ? "Redone" : "Nothing to redo");
}

void delete_selection(App& app) {
    remove_objects(app.scene(), app.selection);
    app.selection.clear();
}

// The copies follow the pointer until they are put down; abandoning the move abandons them.
void duplicate_selection(App& app) {
    if (app.selection.empty() || app.pointer.action != Pointer::Idle) return;
    start_transform(app, Gesture::Move, [&] { app.selection = duplicate_objects(app.scene(), app.selection, {0.0f, 0.0f}); });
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
        [&](const ObjectRef& object, const Traced&) {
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
    cycle_materials(app.scene(), app.selection, step);
    app.inspected_material.clear();
}

// Every sharp corner of the selected paths becomes smooth; when none is sharp, every smooth
// one becomes sharp. A rounded corner keeps its radius.
void next_corner_kind(App& app) {
    for (const ObjectRef& ref : app.selection.items)
        if (Shape* shape = shape_at(app.scene(), ref))
            if (auto* path = std::get_if<Path>(shape)) {
                const int n = (int)path->vertices.size();
                const PathContours boundary(*path);
                const auto corner = [&](int i) { return path->closed ? boundary.joined[i] == i : i > 0 && i < n - 1; };
                bool any_sharp = false;
                for (int i = 0; i < n; ++i) any_sharp = any_sharp || (corner(i) && path->vertices[i].sharp());
                for (int i = 0; i < n; ++i)
                    if (corner(i) && (any_sharp ? path->vertices[i].sharp() : path->vertices[i].smooth))
                        set_corner(*path, i, 0.0f, any_sharp);
            }
}

std::string current_material(App& app) {
    if (!find_material(app.scene(), app.material))
        app.material = app.scene().materials.empty()
            ? first_glass(app.scene())
            : app.scene().materials.begin()->first;
    return app.material;
}

std::string material_for(App& app, const Shape& shape) {
    const std::string id = current_material(app);
    BodyMaterials body;
    body.include(shape);
    if (!body.conflict(app.scene().materials.at(id).kind)) return id;
    // Glass cannot be a line. A mirror for all of them, not one that something else wears.
    const Material* mirror = find_material(app.scene(), "mirror");
    if (mirror && !body.conflict(mirror->kind)) return "mirror";
    const std::string name = mirror ? next_scene_material_id(app.scene(), "mirror") : "mirror";
    app.scene().materials[name] = mat_mirror(0.95f, 0.1f);
    return name;
}

void set_tool(App& app, Tool tool) {
    end_comparison(app);
    app.tool = tool;
    app.pointer.action = Pointer::Idle;
    app.pointer.points.clear();
}

void fit_scene(App& app) {
    app.free_view = true;
    app.view.fit(scene_bounds(app.scene()));
}

void fit_selection(App& app) {
    app.free_view = true;
    if (const auto box = selection_bounds(app.scene(), app.selection)) {
        // A lone point has no size to fit: keep the zoom and centre on it.
        if (box->min == box->max) app.view.camera.center = box->min;
        else app.view.fit(*box, 0.6f);
    } else {
        fit_scene(app);
    }
}

void show_frame(App& app) {
    if (app.free_view) app.free_camera = app.view.camera;
    app.free_view = false; // the frame view keeps itself fitted (app.cpp)
}

void show_free_view(App& app) {
    if (app.free_view) return;
    app.free_view = true;
    if (app.free_camera) app.view.camera = *app.free_camera;
    else app.view.fit(frame_bounds(app.doc.shot), 0.6f); // a step back from the frame
}

void toggle_frame_view(App& app) {
    if (app.free_view) show_frame(app);
    else show_free_view(app);
}

FreeView free_view_of(const App& app) {
    // The viewport's pixels; its size in window coordinates is whole (app.cpp), so the rectangle has the raster's shape.
    const ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
    return {app.view.visible(), std::max(1, (int)std::lround(app.view.size.x * scale.x)), std::max(1, (int)std::lround(app.view.size.y * scale.y))};
}

bool shares_hold(const App& app) {
    Shot measured = app.shares_of;
    measured.look = app.doc.shot.look;
    measured.name = app.doc.shot.name;
    measured.trace.denoise = app.doc.shot.trace.denoise; // the light is measured as it was traced
    return measured == app.doc.shot && (measured.trace.seed_mode == SeedMode::Deterministic || app.shares_frame == app.frame);
}

void measure_light_shares(App& app) {
    app.shares.clear();
    if (!try_render(app, "Light measurement", [&] { app.shares = app.preview.light_shares(app.doc.shot, app.frame); })) return;
    app.shares_of = app.doc.shot;
    app.shares_frame = app.frame;
    if (app.shares.empty()) say(app, "No traced light reaches the frame. Body glow and fill are excluded.");
    else say(app, app.shares[0].source.name() + " gives the frame the largest share of traced light");
}

void apply_look(App& app, const Look& look, const std::string& name) {
    app.doc.commit(); // keep the last slider edit as its own undo step
    app.doc.shot.look = look;
    app.doc.commit();
    say(app, "Look: " + name);
}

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

void browse_shots(App& app) {
    ask(app, Prompt::Open, app.doc.path.empty() ? std::string(LPT2D_SCENES_DIR) + "/" : app.doc.path);
}

void new_version(App& app) { save_shot(app, SaveMode::Version); }

void copy_path(App& app) {
    ImGui::SetClipboardText(app.doc.path.c_str());
    say(app, "Copied " + app.doc.path);
}

const Command kCommands[] = {
    {"File", "New", "Ctrl+N", Ctrl | ImGuiKey_N, [](App& app) { unless_modified(app, "starting a new shot", [&app] { new_shot(app); }); }},
    {"File", "Open...", "Ctrl+O", Ctrl | ImGuiKey_O, browse_shots},
    {"File", "Save", "Ctrl+S", Ctrl | ImGuiKey_S, [](App& app) { save_shot(app, SaveMode::Create); }, nullptr, nullptr, true},
    {"File", "Save New Version", "Ctrl+Alt+S", Ctrl | Alt | ImGuiKey_S, new_version},
    {"File", "Save As...", "Ctrl+Shift+S", Ctrl | Shift | ImGuiKey_S, [](App& app) { ask(app, Prompt::SaveAs, app.doc.suggested_path()); }},
    {"File", "Copy Shot Path", "Ctrl+Shift+C", Ctrl | Shift | ImGuiKey_C, copy_path,
     [](const App& app) { return !app.doc.path.empty(); }},
    {"File", "Export PNG...", "Ctrl+E", Ctrl | ImGuiKey_E,
     [](App& app) { ask(app, Prompt::Export, fs::path(app.doc.suggested_path()).replace_extension(".png").string()); }, nullptr, nullptr, true},
    {"File", "Quit", "Ctrl+Q", Ctrl | ImGuiKey_Q, [](App& app) { unless_modified(app, "quitting", [&app] { app.quit = true; }); }, nullptr, nullptr, true},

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
    {"Edit", "Sharp or Smooth Corners", "J", ImGuiKey_J, next_corner_kind, has_selection},

    {"View", "Frame View", "0", ImGuiKey_0, toggle_frame_view, nullptr, [](const App& app) { return !app.free_view; }},
    {nullptr, "Frame View", "Keypad 0", ImGuiKey_Keypad0, toggle_frame_view},
    {"View", "Fit Scene", "Home", ImGuiKey_Home, fit_scene},
    {"View", "Fit Selection", "F", ImGuiKey_F, fit_selection},
    {"View", "Dim Outside the Frame", "", 0, toggle<&ViewOptions::dim_outside>, nullptr, is_on<&ViewOptions::dim_outside>, true},
    {"View", "Frame Outline", "C", ImGuiKey_C, toggle<&ViewOptions::frame>, nullptr, is_on<&ViewOptions::frame>},
    {"View", "Object Outlines", "V", ImGuiKey_V, toggle<&ViewOptions::outlines>, nullptr, is_on<&ViewOptions::outlines>},
    {"View", "Grid", "Ctrl+'", Ctrl | ImGuiKey_Apostrophe, toggle<&ViewOptions::grid>, nullptr, is_on<&ViewOptions::grid>},
    {"View", "Snap to Grid", "Ctrl+Shift+'", Ctrl | Shift | ImGuiKey_Apostrophe, toggle<&ViewOptions::snap_to_grid>, nullptr,
     is_on<&ViewOptions::snap_to_grid>},
    {"View", "Snap to Objects", "", 0, toggle<&ViewOptions::snap_to_objects>, nullptr, is_on<&ViewOptions::snap_to_objects>},
    {"View", "Hide / Show Selected", "H", ImGuiKey_H, toggle_hidden, has_selection, nullptr, true},
    {"View", "Show All", "Alt+H", Alt | ImGuiKey_H, [](App& app) { app.visibility = {}; },
     [](const App& app) { return app.visibility.filters(); }},
    {"View", "Measure Light Shares", "", 0, measure_light_shares},
    {"View", "Pause Preview", "Space", ImGuiKey_Space, [](App& app) { app.options.preview.paused = !app.options.preview.paused; }, nullptr,
     [](const App& app) { return app.options.preview.paused; }, true},
    {"View", "Version Strip", "", 0, toggle_strip, nullptr, [](const App& app) { return app.strip.enabled; }},
    {"View", "Side Panel", "Tab", ImGuiKey_Tab, toggle<&ViewOptions::panel>, nullptr, is_on<&ViewOptions::panel>, true},
    {"View", "Statistics", "F2", ImGuiKey_F2, toggle<&ViewOptions::stats>, nullptr, is_on<&ViewOptions::stats>},
    {"View", "Shortcuts", "F1", ImGuiKey_F1, toggle<&ViewOptions::shortcuts>, nullptr, is_on<&ViewOptions::shortcuts>},
    {nullptr, "Scene tab", "1", ImGuiKey_1, show_tab<PanelTab::Scene>},
    {nullptr, "Lamps tab", "2", ImGuiKey_2, show_tab<PanelTab::Lamps>},
    {nullptr, "Look tab", "3", ImGuiKey_3, show_tab<PanelTab::Look>},
    {nullptr, "Shot tab", "4", ImGuiKey_4, show_tab<PanelTab::Shot>},
    {nullptr, "Exposure down", "[", ImGuiKey_LeftBracket, [](App& app) { app.doc.shot.look.exposure -= 0.5f; }},
    {nullptr, "Exposure up", "]", ImGuiKey_RightBracket, [](App& app) { app.doc.shot.look.exposure += 0.5f; }},

    {"Tools", "Select", "Q", ImGuiKey_Q, use_tool<Tool::Select>, nullptr, tool_is<Tool::Select>},
    {"Tools", "Erase", "X", ImGuiKey_X, use_tool<Tool::Erase>, nullptr, tool_is<Tool::Erase>},
    {"Tools", "Measure", "M", ImGuiKey_M, use_tool<Tool::Measure>, nullptr, tool_is<Tool::Measure>},
    {"Tools", "Add at the Pointer...", "A", ImGuiKey_A, [](App& app) { app.add_menu = true; }, nullptr, nullptr, true},
};

// The tools that add an object, as menu items.
void add_tools_menu(App& app) {
    for (int i = (int)Tool::Circle; i < kToolCount; ++i) {
        if ((Tool)i == Tool::PointLight) ImGui::Separator();
        if (ImGui::MenuItem(tool_name((Tool)i), nullptr, app.tool == (Tool)i)) set_tool(app, (Tool)i);
    }
}

void menu_item(App& app, const Command& c) {
    const bool enabled = !c.enabled || c.enabled(app);
    if (ImGui::MenuItem(c.name, c.keys, c.checked && c.checked(app), enabled)) c.run(app);
}

void draw_menu(App& app, const char* menu) {
    for (const Command& c : kCommands) {
        if (!c.menu || std::string_view(c.menu) != menu) continue;
        if (c.separator) ImGui::Separator();
        menu_item(app, c);
    }
}

// Commands of a menu by name, for the menu a right click opens.
void menu_items(App& app, const char* menu, std::initializer_list<std::string_view> names) {
    for (std::string_view name : names)
        for (const Command& c : kCommands)
            if (c.menu && std::string_view(c.menu) == menu && name == c.name) menu_item(app, c);
}

} // namespace

void draw_menu_bar(App& app) {
    if (!ImGui::BeginMainMenuBar()) return;
    for (const char* menu : {"File", "Edit", "View", "Tools"})
        if (ImGui::BeginMenu(menu)) {
            draw_menu(app, menu);
            if (std::string_view(menu) == "Tools") {
                ImGui::Separator();
                add_tools_menu(app);
            }
            ImGui::EndMenu();
        }
    ImGui::Separator();
    if (ImGui::Button("Shots")) browse_shots(app);
    ImGui::SetItemTooltip("Browse shots in this folder   Ctrl+O");
    if (ImGui::Button("Save New Version")) new_version(app);
    ImGui::SetItemTooltip("Save and switch to a new numbered file   Ctrl+Alt+S");
    ImGui::Separator();
    ImGui::Text("Current   %s%s", file_caption(shot_name(app), 300 * app.dpi).c_str(), app.doc.modified() ? " *" : "");
    if (!app.doc.path.empty()) {
        ImGui::SetItemTooltip("%s", app.doc.path.c_str());
        if (ImGui::SmallButton("Copy Path")) copy_path(app);
        ImGui::SetItemTooltip("Copy the full path   Ctrl+Shift+C");
    }
    ImGui::Separator();
    draw_compare_menu(app);
    ImGui::EndMainMenuBar();
}

void draw_context_menus(App& app) {
    if (std::exchange(app.context_menu, false)) ImGui::OpenPopup("context");
    if (std::exchange(app.add_menu, false)) ImGui::OpenPopup("add");
    if (ImGui::BeginPopup("context")) {
        if (!app.selection.empty()) {
            menu_items(app, "Edit", {"Cut", "Copy", "Duplicate", "Delete"});
            ImGui::Separator();
            menu_items(app, "Edit", {"Move", "Rotate", "Scale", "Group", "Ungroup"});
            menu_items(app, "View", {"Hide / Show Selected", "Fit Selection"});
            ImGui::Separator();
        }
        menu_items(app, "Edit", {"Paste", "Select All"});
        if (ImGui::BeginMenu("Add")) {
            add_tools_menu(app);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        menu_items(app, "View", {"Frame View", "Fit Scene", "Show All"});
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("add")) {
        ImGui::TextDisabled("Add");
        add_tools_menu(app);
        ImGui::EndPopup();
    }
}

void handle_shortcuts(App& app) {
    const ImGuiIO& io = ImGui::GetIO();
    // Active widgets, questions and viewport gestures get their own keys.
    if (io.WantTextInput || app.prompt.kind != Prompt::None || app.preview.rendering_final()) return;
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) { // a menu or a combo has them
        // Escape closes the last one opened, and does nothing else.
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::ClosePopupToLevel(ImGui::GetCurrentContext()->OpenPopupStack.Size - 1, true);
        return;
    }
    // A line drawn click by click goes on for as long as one likes: only what takes back a point is its own.
    const bool drawing = app.pointer.action == Pointer::Place && placed_by_clicks(app.tool);
    if (io.WantCaptureKeyboard || (app.pointer.action != Pointer::Idle && !drawing) || ImGui::GetDragDropPayload()) return;

    // ImGui can already have consumed Escape and cleared a drag payload in NewFrame.
    const bool escape = ImGui::Shortcut(ImGuiKey_Escape | io.KeyMods, ImGuiInputFlags_RouteAlways);
    if (app.comparison.active()) {
        if (escape) {
            end_comparison(app);
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_0, false) || ImGui::IsKeyPressed(ImGuiKey_Keypad0, false)) {
            app.comparison.view = {.paired = app.comparison.view.paired};
            return;
        }
    }
    if (escape && !drawing) {
        // Escape backs out one step: of what is being drawn, of the tool, of the group, of the selection.
        if (app.tool != Tool::Select) set_tool(app, Tool::Select);
        else if (!app.selection.empty() || !app.inspected_material.empty()) {
            app.selection.clear();
            app.inspected_material.clear();
        } else app.editing_group.clear();
        return;
    }
    // A frame can take longer than a quick tap: a Ctrl let go of in the frame its key arrived in still counts, or
    // Ctrl+S would now and then be S, and scale the selection instead of saving.
    ImGuiKeyChord mods = io.KeyMods;
    for (const ImGuiKey mod : {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiMod_Alt})
        if (ImGui::IsKeyReleased(mod)) mods |= mod;
    // On some keyboards a digit is typed with Shift.
    const auto held = [&](ImGuiKeyChord chord) {
        const int key = chord & ~ImGuiMod_Mask_;
        return key >= ImGuiKey_0 && key <= ImGuiKey_9 ? mods & ~ImGuiMod_Shift : mods;
    };
    for (const Command& c : kCommands)
        if (c.chord && (c.chord & ImGuiMod_Mask_) == held(c.chord) && ImGui::IsKeyPressed((ImGuiKey)(c.chord & ~ImGuiMod_Mask_), false)) {
            if (drawing && (c.run == undo || c.chord == ImGuiKey_Backspace)) return;
            if (!c.enabled || c.enabled(app)) c.run(app);
            else say(app, std::string(c.name) + (c.enabled == has_selection ? ": nothing is selected" : ": nothing to do"));
            return;
        }
}

void draw_shortcuts_window(App& app) {
    if (!app.options.shortcuts) return;
    ImGui::SetNextWindowSize({std::min(720 * app.dpi, app.view.size.x), std::min(820 * app.dpi, app.view.size.y)}, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos({app.view.origin.x + 0.5f * app.view.size.x, app.view.origin.y + 0.5f * app.view.size.y}, ImGuiCond_FirstUseEver, {0.5f, 0.5f});
    if (ImGui::Begin("Shortcuts", &app.options.shortcuts)) {
        const auto begin_table = [&](const char* name) {
            if (!ImGui::BeginTable(name, 2, ImGuiTableFlags_RowBg)) return false;
            ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthFixed, 184 * app.dpi);
            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
            return true;
        };
        const auto row = [](const char* keys, const char* what) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(keys);
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", what);
        };
        const char* menu = nullptr; // commands without a menu are listed with the one before them
        bool table = false;
        for (const Command& c : kCommands) {
            if (c.menu && (!menu || std::string_view(c.menu) != menu)) {
                if (table) ImGui::EndTable();
                menu = c.menu;
                section(menu);
                table = begin_table(menu);
            }
            if (table && c.chord) row(c.keys, c.name);
        }
        if (table) {
            row("Esc", "Abandon the gesture; then leave the tool, the selection, the group");
            ImGui::EndTable();
        }
        section("Compare");
        if (begin_table("compare")) {
            row("Right click a version", "Compare with that file, or the current shot as last saved");
            row("Drag divider", "Wipe between the pictures");
            row("Wheel / right drag / 0", "Zoom / pan both pictures / reset the comparison view");
            row("Hold `", "Show the reference alone");
            row("Esc", "End comparison");
            ImGui::EndTable();
        }
        section("Pointer");
        if (begin_table("pointer")) {
            row("Wheel", "Zoom about the pointer: a free view, which 0 leaves for the frame");
            row("Middle or right drag", "Pan");
            row("Right click", "Menu of what can be done there");
            row("Shift + wheel", "Brighten or dim the selected lamps");
            row("Click", "Select; with Shift or Ctrl, add to or remove from the selection");
            row("Drag an object", "Move the selection");
            row("Drag empty space", "Select what the rectangle touches");
            row("Double click a group", "Edit its members; double click empty space to leave");
            row("Drag a handle", "Reshape the selected object, or the frame");
            row("During G / R / S", "X or Y: along one axis.  Shift: in steps.  Digits: type the value.");
            row("", "Click or Enter: accept.  Esc or right click: abandon.");
            row("Placing a path", "Click: add a point.  Enter or double click: finish.  Backspace: remove the last.");
            row("Placing anything else", "Drag from its centre or first end. Hold Shift to keep the tool.");
            row("Erasing", "Click an object or drag across several. Esc or right click: put them back.");
            ImGui::EndTable();
        }
    }
    ImGui::End();
}
