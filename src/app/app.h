#pragma once

// The editor: its state, and the functions that act on it, listed under the
// file that implements them.
//
// State has three owners. The Document owns the shot and its history. The
// Preview owns the rendered image. Everything else here is the view: what is
// selected and hidden, where the viewport looks, what the pointer is doing.
// Nothing of the view is saved, undone, or changes what a render produces.
//
// The viewport shows one of two things. The frame view shows the shot's frame,
// whole, in the pixels an export has. Looking anywhere else (panning, zooming,
// fitting something) makes it a free view: a camera of its own, for which the
// preview renders what it sees, with the frame drawn over it.

#include "document.h"
#include "looks.h"
#include "manipulate.h"
#include "objects.h"
#include "preview.h"
#include "renderer.h"
#include "scene_ops.h"
#include "thumbnails.h"
#include "versions.h"
#include "view.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct GLFWwindow;

enum class Tool { Select, Erase, Measure, Circle, Ellipse, Segment, Arc, Path, PointLight, SegmentLight, NeonLight, ProjectorLight };
inline constexpr int kToolCount = (int)Tool::ProjectorLight + 1;

const char* tool_name(Tool tool);
const char* tool_keys(Tool tool); // its shortcut, or ""
const char* tool_hint(Tool tool); // how it is used, in a line
inline bool adds_object(Tool tool) { return tool >= Tool::Circle; }
// The tool whose object is placed a click at a time: every outline that is not one of the others'.
inline bool placed_by_clicks(Tool tool) { return tool == Tool::Path || tool == Tool::NeonLight; }

// The handles of the shot's frame, shown when it can be seen.
enum class FrameHandle { None, BottomLeft, BottomRight, TopRight, TopLeft, Label }; // dragging its label moves it

// What the pointer is doing in the viewport.
struct Pointer {
    enum Action {
        Idle,
        Press,       // the button went down on an object; it becomes Move if the pointer travels
        Move,        // dragging the selection
        DragHandle,
        DragFrame,
        BoxSelect,
        Transform,   // a move, rotation or scaling started from the keyboard, ended by a click or Enter
        Place,       // an object of the current tool is being drawn
        Measure,
        Erase,       // a stroke of the eraser: what it passes over goes
    };
    Action action = Idle;
    bool panning = false;       // alongside any action
    Vec2 pressed_at;            // screen
    Vec2 pressed_world;
    Handle handle;
    FrameHandle frame_handle = FrameHandle::None;
    Bounds frame_before{};
    Shot before;                // the shot when the action began, put back if it is abandoned
    Gesture gesture;
    std::optional<Bounds> moving;   // Move: bounds of the selection before it, and
    std::vector<Bounds> anchors;    // of what it can be lined up with
    std::vector<Vec2> points;   // of the object being placed, in world space
    std::vector<char> smooth;   // Path: which of them the outline curves past, the others being corners
    Vec2 stroke_from;           // Erase: where the stroke had got to, in world space
    int erased = 0;             // Erase: objects the stroke has taken
    bool context_press = false; // the right button went down and has not travelled: a menu if it comes up so

    // Under the pointer while it is idle.
    ObjectRef hovered; // actual member, even when a click would select a group
    ObjectRef reveal;  // one click in the viewport, consumed by the panel
    int hovered_handle = -1;
    FrameHandle hovered_frame_handle = FrameHandle::None;
};

struct ViewOptions {
    bool outlines = true;
    bool grid = false;
    bool snap_to_grid = false;
    bool snap_to_objects = true;
    bool frame = true;      // the shot's frame and its handles
    bool dim_outside = true; // in a free view, darken what the frame leaves out
    bool panel = true;
    bool stats = false;
    bool shortcuts = false;
    PreviewOptions preview;
};

// A question that needs an answer before anything else: a path to type, or changes to save.
struct Prompt {
    enum Kind { None, Open, Compare, SaveAs, Version, Export, SavePreset, Unsaved, Rename, Trash } kind = None;
    std::string text;               // the path, preset name or pending action
    std::string error;
    std::function<void()> then;     // after saving or explicitly discarding changes
    bool opened = false;
    // The directory being browsed, as last listed.
    bool browsing_shots() const { return kind == Open || kind == Compare; }
    std::string listed, filter, replace;
    std::filesystem::file_time_type listed_time{};
    bool changed_on_disk = false; // the file to replace is not the one that was opened or last saved
    std::filesystem::path version_file;
    std::optional<FileStamp> confirmed;
    std::vector<std::string> directories, files;
};

enum class PanelTab { Scene, Lamps, Look, Shot };

struct App {
    explicit App(Sampling sampling = Sampling::Standard)
        : preview(sampling), thumbnails(sampling), reference(sampling) {}

    GLFWwindow* window = nullptr;
    float dpi = 1.0f;

    Document doc;
    int frame = 0; // the frame number the shot is rendered at; not part of the shot
    Preview preview;
    Thumbnails thumbnails;
    struct Strip {
        bool enabled = strip_enabled();
        std::string listed;
        std::vector<std::filesystem::path> files;
        double refresh_at = 0;
        std::optional<Bounds> live; // screen rectangle of the current picture
        bool reveal = false; // scroll the current tile into view
    } strip;
    Reference reference;
    struct Comparison {
        std::string path;
        bool last_saved = false;
        CompareView view;
        bool wiping = false, panning = false;
        bool active() const { return !path.empty(); }
    } comparison;

    Selection selection;
    std::string editing_group; // the group whose members are edited; empty at top level
    Visibility visibility;
    Clipboard clipboard;
    std::string material; // the material new shapes get
    std::string inspected_material; // explicit library or surface choice, otherwise edit the selected bodies
    Selection linked; // outlines previewed by a row in the side panel

    ViewTransform view;
    Vec2 frame_area{}; // available to the fitted picture, after margins
    bool free_view = false;                // the viewport looks elsewhere than at the frame
    std::optional<ViewCamera> free_camera; // where the free view last looked, to go back to
    ViewOptions options;
    Tool tool = Tool::Select;
    Pointer pointer;
    std::vector<Handle> handles;     // of the selection, this frame
    std::vector<AlignGuide> guides;  // of the move in progress

    // Look presets, read when their list opens.
    struct Preset {
        std::string name;
        std::optional<Look> look;
        std::string error;
    };
    std::vector<Preset> presets;
    // Each source's share of traced light in the frame, as last measured, and the shot it was measured on (its look aside).
    std::vector<LightShare> shares;
    Shot shares_of;
    int shares_frame = 0;            // whose rays they were measured with
    bool add_menu = false;           // open the menu of things to add, at the pointer
    bool context_menu = false;       // open the menu of what can be done here

    float picture_height = 0.0f;     // of the panel's foot, as last drawn
    PanelTab tab = PanelTab::Scene;
    bool switch_tab = false;         // the tab was changed from the keyboard
    Prompt prompt;
    struct Export {
        std::string path;
        Saving how = SaveMode::Create;
    } pending_export;
    bool render_failed = false;
    std::string title;               // the window's, as last set
    std::string message;             // shown in the status bar
    bool message_is_error = false;
    double message_at = 0.0;
    bool quit = false;

    Scene& scene() { return doc.shot.scene; }
    // Whether something is changing the shot right now (see Document::settle).
    bool editing() const;
};

// ─── app.cpp ────────────────────────────────────────────────────────────

struct AppConfig {
    int width = 1600;
    int height = 900;
    Sampling sampling = Sampling::Standard;
    std::string scene; // a built-in shot's name or a path; empty for an empty room
};
int run_app(const AppConfig& config);

void say(App& app, std::string message, bool error = false);
// Catch failures at the GPU call so ImGui can finish the current frame.
bool try_render(App& app, const char* action, const std::function<void()>& render);
void update_preview(App& app, const Scene& scene);

// ─── commands.cpp ───────────────────────────────────────────────────────

std::string shot_name(const App& app);
bool compare_with(App& app, const std::string& path, std::string* error = nullptr);
void compare_last_saved(App& app);
void end_comparison(App& app);
void new_shot(App& app);
bool open_shot(App& app, const std::string& name_or_path, std::string* error = nullptr);
// Save from a command or the unsaved question. A missing name leads to the browser.
bool save_shot(App& app, Saving how, std::string path = {});
void export_frame(App& app, const std::string& path, const Saving& how);
std::string expand_home(std::string path);
// Run `action` now, or after saving or explicitly discarding unsaved changes.
void unless_modified(App& app, std::string before, std::function<void()> action);
// Ask for a path or a name, starting from `text`.
void ask(App& app, Prompt::Kind kind, std::string text);

void undo(App& app);
void redo(App& app);
void delete_selection(App& app);
void duplicate_selection(App& app);
void copy_selection(App& app);
void cut_selection(App& app);
void paste(App& app);
void select_all(App& app);
void group_selection(App& app);
void ungroup_selection(App& app);
void toggle_hidden(App& app);
void next_material(App& app, int step);
void next_corner_kind(App& app);
void set_tool(App& app, Tool tool);
// Looking at something makes the view a free one; the frame view is the way back.
void fit_scene(App& app);
void fit_selection(App& app);
void show_frame(App& app);
void show_free_view(App& app);     // where the free view last looked, or a little way back from the frame
void toggle_frame_view(App& app);
// The world rectangle and raster the preview renders for the free view.
FreeView free_view_of(const App& app);
void measure_light_shares(App& app);
bool shares_hold(const App& app); // whether what was last measured is still true
void apply_look(App& app, const Look& look, const std::string& name);
// The material new shapes are given; the library gets a glass if it is empty.
std::string current_material(App& app);
// The current material, or a mirror where a shape drawn cannot be of that one.
std::string material_for(App& app, const Shape& shape);

void draw_menu_bar(App& app);
void handle_shortcuts(App& app);
void draw_shortcuts_window(App& app);
// The menu a right click opens in the viewport, and the one of things to add.
void draw_context_menus(App& app);

// ─── strip.cpp ──────────────────────────────────────────────────────────

void toggle_strip(App& app);
void draw_strip(App& app); // takes its height out of the viewport
void draw_live_tile(const App& app);
void draw_compare_menu(App& app);
bool version_prompt(App& app, bool& cancel);
void update_comparison(App& app);
bool reference_only();

// ─── viewport.cpp ───────────────────────────────────────────────────────

// `outlined` is the scene as it is outlined and can be picked: without hidden objects.
void update_viewport(App& app, const Scene& outlined);
// Begin moving, rotating or scaling the selection with the pointer, until a click or Enter.
// `first` changes the shot as part of the same step.
void start_transform(App& app, Gesture::Kind kind, const std::function<void()>& first = {});
// The object the current tool adds for `points` (world space), in the
// coordinates of the group being edited, whose transform is `placement`.
struct Candidate {
    std::optional<Shape> shape;
    std::optional<Light> light;
    Transform2D placement;
};
Candidate candidate(const App& app, std::span<const Vec2> points, bool closed = false);
// Whether a click there ends the path being placed by closing it: on its first point.
bool closes_path(const App& app, Vec2 world);
float grid_spacing(const App& app);
Vec2 snapped(const App& app, Vec2 world);
Vec2 pointer_world(const App& app);
// World length of `pixels` on screen.
float world_length(const App& app, float pixels);
// The frame's label, and where it is drawn (screen): its handle for moving the frame.
std::string frame_label(const App& app);
void frame_label_rect(const App& app, Vec2& min, Vec2& max);

// ─── overlay.cpp ────────────────────────────────────────────────────────

void draw_viewport(App& app, const Scene& outlined);

// ─── browser.cpp ────────────────────────────────────────────────────────
void draw_thumbnail(Bounds rect, unsigned texture, int width, int height);
const Thumbnails::Tile* draw_file_thumbnail(App& app, const std::filesystem::path& path, Bounds rect);
bool browse(App& app, float width);
bool accept_file(App& app);

// ─── panels.cpp ─────────────────────────────────────────────────────────

void draw_tool_bar(App& app, float top, float bottom, float width);
void draw_side_panel(App& app, float top, float bottom, float width);
inline constexpr char kMaterialPayload[] = "LPT2D_MATERIAL";
bool material_combo(App& app, const char* label, std::string& material_id, const char* none, const BodyMaterials* bodies = nullptr);
void draw_status_bar(App& app, float height);
void draw_stats_window(App& app);
void draw_prompt(App& app);

// ─── properties.cpp ─────────────────────────────────────────────────────

void draw_properties(App& app);
void draw_spectrum(LightSpectrum& spectrum); // its kind and its numbers
