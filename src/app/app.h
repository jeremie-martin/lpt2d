#pragma once

// The editor: its state, and the functions that act on it, listed under the
// file that implements them.
//
// State has three owners. The Document owns the shot and its history. The
// Preview owns the rendered frame. Everything else here is the view: what is
// selected and hidden, where the viewport looks, what the pointer is doing.
// Nothing of the view is saved, undone, or changes what a render produces.

#include "document.h"
#include "manipulate.h"
#include "objects.h"
#include "preview.h"
#include "scene_ops.h"
#include "view.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct GLFWwindow;

enum class Tool { Select, Measure, Circle, Segment, Arc, Bezier, Polygon, Ellipse, Path, PointLight, SegmentLight, ProjectorLight };

const char* tool_name(Tool tool);
// Tools whose object is placed with several clicks and finished with Enter.
inline bool placed_by_clicks(Tool tool) { return tool == Tool::Polygon || tool == Tool::Path; }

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

    // Under the pointer while it is idle.
    ObjectRef hovered;
    int hovered_handle = -1;
    FrameHandle hovered_frame_handle = FrameHandle::None;
};

struct ViewOptions {
    bool outlines = true;
    bool grid = false;
    bool snap_to_grid = false;
    bool snap_to_objects = true;
    bool frame = true;      // the shot's frame and its handles
    bool panel = true;
    bool stats = false;
    bool shortcuts = false;
    PreviewOptions preview;
    bool show_held = false; // show the held image instead of the current one
};

// A question that needs an answer before anything else: a path to type, or changes to give up.
struct Prompt {
    enum Kind { None, Open, SaveAs, Export, Discard } kind = None;
    std::string text;               // the path being typed
    std::string error;
    std::function<void()> then;     // Discard: what to do once the changes are given up
    bool opened = false;
};

enum class PanelTab { Scene, Shot, Look };

struct App {
    GLFWwindow* window = nullptr;
    float dpi = 1.0f;

    Document doc;
    int frame = 0; // the frame number the shot is rendered at; not part of the shot
    Preview preview;

    Selection selection;
    std::string editing_group; // the group whose members are edited; empty at top level
    Visibility visibility;
    Clipboard clipboard;
    std::string material;      // the library material new shapes get and the Materials section edits

    ViewTransform view;
    bool fit_pending = false;  // show the whole frame once the window is laid out
    ViewOptions options;
    Tool tool = Tool::Select;
    Pointer pointer;
    std::vector<Handle> handles;     // of the selection, this frame
    std::vector<AlignGuide> guides;  // of the move in progress

    PanelTab tab = PanelTab::Scene;
    bool switch_tab = false;         // the tab was changed from the keyboard
    Prompt prompt;
    std::string export_path;         // where the frame being rendered will be written
    std::string title;               // the window's, as last set
    std::string message;             // shown in the status bar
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
    std::string scene; // a built-in shot's name or a path; empty for an empty room
};
int run_app(const AppConfig& config);

void say(App& app, std::string message);

// ─── commands.cpp ───────────────────────────────────────────────────────

void new_shot(App& app);
bool open_shot(App& app, const std::string& name_or_path, std::string* error = nullptr);
void save_shot(App& app);                          // asks for a path if the document has none
bool save_shot_as(App& app, const std::string& path, std::string* error = nullptr);
void export_frame(App& app, const std::string& path);
std::string default_export_path(const App& app);
// Run `action` now, or once the user agrees to lose unsaved changes.
void unless_modified(App& app, std::function<void()> action);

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
void set_tool(App& app, Tool tool);
void fit_scene(App& app);
void fit_selection(App& app);
void fit_frame(App& app);
// The material new shapes are given; the library gets a glass if it is empty.
std::string current_material(App& app);

void draw_menu_bar(App& app);
void handle_shortcuts(App& app);
void draw_shortcuts_window(App& app);

// ─── viewport.cpp ───────────────────────────────────────────────────────

// `outlined` is the scene as it is outlined and can be picked: without hidden objects.
void update_viewport(App& app, const Scene& outlined);
// Begin moving, rotating or scaling the selection with the pointer, until a click or Enter.
void start_transform(App& app, Gesture::Kind kind);
// The object the current tool adds for `points` (world space), in the
// coordinates of the group being edited, whose transform is `placement`.
struct Candidate {
    std::optional<Shape> shape;
    std::optional<Light> light;
    Transform2D placement;
};
Candidate candidate(const App& app, std::span<const Vec2> points);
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

// ─── panels.cpp ─────────────────────────────────────────────────────────

void draw_side_panel(App& app, float top, float bottom, float width);
void draw_status_bar(App& app, float height);
void draw_stats_window(App& app);
void draw_prompt(App& app);

// ─── properties.cpp ─────────────────────────────────────────────────────

void draw_properties(App& app);
void draw_materials(App& app);
