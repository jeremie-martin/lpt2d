// What the pointer does in the viewport: panning and zooming, selecting,
// moving and reshaping objects, placing new ones, erasing, moving the frame.

#include "app.h"

#include "widgets.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <variant>

namespace {

constexpr float kPickPixels = 7.0f;
constexpr float kDragPixels = 4.0f;    // travel that turns a press into a drag
constexpr float kPlacedPixels = 60.0f; // size of an object placed with a click instead of a drag

bool has_frame_aspect(const Camera2D& camera) { return camera.width.has_value() && !camera.bounds; }

// Make `frame` (which has the canvas's aspect) what the shot shows, in the form the camera is authored in.
void set_frame(Shot& shot, const Bounds& frame) {
    if (has_frame_aspect(shot.camera)) {
        shot.camera.center = (frame.min + frame.max) * 0.5f;
        shot.camera.width = frame.max.x - frame.min.x;
    } else {
        shot.camera = {};
        shot.camera.bounds = frame;
    }
}

Vec2 frame_corner(const Bounds& b, FrameHandle h) {
    switch (h) {
    case FrameHandle::BottomLeft: return b.min;
    case FrameHandle::BottomRight: return {b.max.x, b.min.y};
    case FrameHandle::TopRight: return b.max;
    default: return {b.min.x, b.max.y};
    }
}

FrameHandle opposite(FrameHandle h) {
    switch (h) {
    case FrameHandle::BottomLeft: return FrameHandle::TopRight;
    case FrameHandle::BottomRight: return FrameHandle::TopLeft;
    case FrameHandle::TopRight: return FrameHandle::BottomLeft;
    default: return FrameHandle::BottomRight;
    }
}

FrameHandle pick_frame_handle(const App& app, Vec2 mouse, Vec2 world, float reach) {
    const Bounds frame = frame_bounds(app.doc.shot);
    for (FrameHandle h : {FrameHandle::BottomLeft, FrameHandle::BottomRight, FrameHandle::TopRight, FrameHandle::TopLeft})
        if ((frame_corner(frame, h) - world).length() < reach) return h;
    Vec2 min, max;
    frame_label_rect(app, min, max);
    if (mouse.x >= min.x && mouse.x <= max.x && mouse.y >= min.y && mouse.y <= max.y) return FrameHandle::Label;
    return FrameHandle::None;
}

// The frame with one corner dragged to `to`: the opposite corner stays, the canvas's aspect is kept.
Bounds dragged_frame(const Bounds& before, FrameHandle h, Vec2 to, float aspect) {
    const Vec2 fixed = frame_corner(before, opposite(h)), was = frame_corner(before, h);
    const float width = std::max({std::abs(to.x - fixed.x), std::abs(to.y - fixed.y) * aspect, 1e-3f});
    const Vec2 corner{fixed.x + (was.x > fixed.x ? width : -width), fixed.y + (was.y > fixed.y ? width : -width) / aspect};
    return {{std::min(fixed.x, corner.x), std::min(fixed.y, corner.y)}, {std::max(fixed.x, corner.x), std::max(fixed.y, corner.y)}};
}

void begin_action(App& app, Pointer::Action action) {
    app.doc.commit(); // what came just before is a step of its own
    app.pointer.action = action;
    app.pointer.before = app.doc.shot;
}

void abandon(App& app) {
    Pointer& p = app.pointer;
    if (p.action != Pointer::Place && p.action != Pointer::BoxSelect && p.action != Pointer::Measure && p.action != Pointer::Press)
        app.doc.shot = p.before;
    if (p.action == Pointer::Erase && p.erased > 0) say(app, "Put back what the stroke had erased");
    p.action = Pointer::Idle;
    p.points.clear();
}

// Take `objects` out of the scene, as part of the stroke under way.
void erase(App& app, const std::vector<ObjectRef>& objects) {
    Selection gone;
    for (const ObjectRef& ref : objects)
        if (exists(app.scene(), ref)) gone.add(ref);
    app.pointer.erased += (int)gone.items.size();
    remove_objects(app.scene(), gone);
}

// Shift and the wheel: the selected lamps, brighter or dimmer by a tenth a notch.
void scale_selected_lamps(App& app, float factor) {
    Scene& scene = app.scene();
    for (const Source& source : sources(scene))
        if (selected(scene, app.selection, source)) set_brightness(scene, source, factor * brightness(scene, source));
}

// What a move can be lined up with: the frame, and whatever could be selected alongside and is not.
void note_surroundings(App& app) {
    Pointer& p = app.pointer;
    p.moving = selection_bounds(app.scene(), app.selection);
    p.anchors.assign(1, frame_bounds(app.doc.shot));
    std::vector<ObjectRef> seen;
    const auto consider = [&](const ObjectRef& object) {
        const ObjectRef ref = selectable(object, app.editing_group);
        if (!ref || app.selection.contains(ref) || !app.visibility.shows(ref.id)) return;
        if (std::find(seen.begin(), seen.end(), ref) != seen.end()) return;
        seen.push_back(ref);
        if (const auto box = object_bounds(app.scene(), ref)) p.anchors.push_back(*box);
    };
    for_each_placed(app.scene(), [&](const ObjectRef& o, const Traced&) { consider(o); },
                    [&](const ObjectRef& o, const Light&) { consider(o); });
}

void begin_gesture(App& app, Pointer::Action action, Gesture::Kind kind, Vec2 from, const std::function<void()>& first = {}) {
    const auto box = selection_bounds(app.scene(), app.selection);
    if (!box) return;
    begin_action(app, action);
    if (first) first();
    app.pointer.gesture = Gesture{kind, app.scene(), (box->min + box->max) * 0.5f, from, false, false, {}};
    note_surroundings(app);
}

// The move for the pointer at `world`, brought onto the grid and into line with other objects as the options say.
GestureValue snapped_move(App& app, Vec2 world) {
    Pointer& p = app.pointer;
    GestureValue value = gesture_value(p.gesture, world, false);
    if (!p.gesture.typed.empty()) return value;
    if (app.options.snap_to_grid) {
        const float step = grid_spacing(app);
        value.delta = {std::round(value.delta.x / step) * step, std::round(value.delta.y / step) * step};
    }
    if (app.options.snap_to_objects && p.moving) {
        const Bounds moved{p.moving->min + value.delta, p.moving->max + value.delta};
        Vec2 shift = align(moved, p.anchors, world_length(app, kPickPixels), &app.guides);
        if (p.gesture.only_x) shift.y = 0;
        if (p.gesture.only_y) shift.x = 0;
        value.delta = value.delta + shift;
    }
    return value;
}

void place(App& app, std::span<const Vec2> points, bool closed = false) {
    Candidate c = candidate(app, points, closed);
    ObjectRef added;
    if (c.shape) {
        shape_material_id(*c.shape) = material_for(app, *c.shape);
        added = add_shape(app.scene(), std::move(*c.shape), app.editing_group);
    } else if (c.light) {
        added = add_light(app.scene(), std::move(*c.light), app.editing_group);
    }
    if (added) app.selection.set(added);
    app.pointer.action = Pointer::Idle;
    app.pointer.points.clear();
    app.pointer.smooth.clear();
    if (added && !ImGui::GetIO().KeyShift) app.tool = Tool::Select;
}

// Keys of a transform started from the keyboard: an axis to keep to, a value typed in place of the pointer's.
void transform_keys(App& app) {
    Gesture& g = app.pointer.gesture;
    if (ImGui::IsKeyPressed(ImGuiKey_X, false)) { g.only_x = !g.only_x; g.only_y = false; }
    if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) { g.only_y = !g.only_y; g.only_x = false; }
    // What is typed and not which keys: they differ from one keyboard to another.
    for (const ImWchar c : ImGui::GetIO().InputQueueCharacters) {
        if (c >= '0' && c <= '9') g.typed += (char)c;
        else if ((c == '.' || c == ',') && g.typed.find('.') == std::string::npos) g.typed += '.';
        else if (c == '-') g.typed = g.typed.starts_with('-') ? g.typed.substr(1) : "-" + g.typed;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Backspace) && !g.typed.empty()) g.typed.pop_back();
}

} // namespace

void start_transform(App& app, Gesture::Kind kind, const std::function<void()>& first) {
    end_comparison(app);
    if (app.pointer.action == Pointer::Idle) begin_gesture(app, Pointer::Transform, kind, pointer_world(app), first);
}

float world_length(const App& app, float pixels) { return pixels * app.dpi / app.view.camera.zoom; }

Vec2 pointer_world(const App& app) { return app.view.to_world(vec(ImGui::GetMousePos())); }

float grid_spacing(const App& app) {
    // Lines about 80 pixels apart, at 1, 2 or 5 times a power of ten.
    const float wanted = world_length(app, 80.0f);
    const float base = std::pow(10.0f, std::floor(std::log10(wanted)));
    const float ratio = wanted / base;
    return base * (ratio < 1.5f ? 1.0f : ratio < 3.5f ? 2.0f : ratio < 7.5f ? 5.0f : 10.0f);
}

Vec2 snapped(const App& app, Vec2 world) {
    if (!app.options.snap_to_grid) return world;
    const float step = grid_spacing(app);
    return {std::round(world.x / step) * step, std::round(world.y / step) * step};
}

std::string frame_label(const App& app) {
    const Shot& shot = app.doc.shot;
    return (shot.name.empty() ? std::string("frame") : shot.name) + "  " + std::to_string(shot.canvas.width) + " x " +
           std::to_string(shot.canvas.height);
}

void frame_label_rect(const App& app, Vec2& min, Vec2& max) {
    const Bounds frame = frame_bounds(app.doc.shot);
    const ImVec2 size = ImGui::CalcTextSize(frame_label(app).c_str());
    const Vec2 corner = app.view.to_screen({frame.min.x, frame.max.y});
    min = {corner.x, corner.y - size.y - 6.0f * app.dpi};
    max = {corner.x + size.x + 12.0f * app.dpi, corner.y};
}

bool closes_path(const App& app, Vec2 world) {
    const Pointer& p = app.pointer;
    return p.action == Pointer::Place && placed_by_clicks(app.tool) && p.points.size() >= 3 &&
           (world - p.points.front()).length() <= world_length(app, kPickPixels);
}

Candidate candidate(const App& app, std::span<const Vec2> world_points, bool closed) {
    Candidate c;
    if (world_points.empty()) return c;
    if (const Group* group = find_group(app.doc.shot.scene, app.editing_group)) c.placement = group->transform;
    std::vector<Vec2> pts;
    for (Vec2 p : world_points) pts.push_back(to_local(c.placement, p));
    const Vec2 p = pts.front(), q = pts.back(), d = q - p;
    const float length = d.length();
    switch (app.tool) {
    case Tool::Circle: c.shape = Circle{{}, p, std::max(length, 1e-3f), {}}; break;
    case Tool::Segment: c.shape = Segment{{}, p, q, {}}; break;
    // A half turn, bulging towards the pointer.
    case Tool::Arc: c.shape = Arc{{}, p, std::max(length, 1e-3f), normalize_angle(std::atan2(d.y, d.x) - 0.5f * PI), PI, {}}; break;
    case Tool::Ellipse: c.shape = Ellipse{{}, p, std::max(std::abs(d.x), 1e-3f), std::max(std::abs(d.y), 1e-3f), 0.0f, {}}; break;
    case Tool::Path:
    case Tool::NeonLight:
        // Through its points in turn: a corner at each, or a curve past those marked smooth.
        if (pts.size() >= 2) {
            const std::vector<char>& smooth = app.pointer.smooth;
            Path path;
            path.closed = closed && pts.size() >= 3;
            for (size_t i = 0; i < pts.size(); ++i) {
                const bool end = !path.closed && (i == 0 || i + 1 == pts.size()); // an open path ends where it ends
                path.vertices.push_back({pts[i], 0.0f, !end && i < smooth.size() && smooth[i] != 0});
            }
            if (app.tool == Tool::Path) c.shape = std::move(path);
            else {
                NeonLight light;
                light.vertices = std::move(path.vertices);
                light.closed = path.closed;
                light.spectrum = light_spectrum_color({0.39f, 0.72f, 1.0f}); // a white halo would hardly show
                c.light = std::move(light);
            }
        }
        break;
    case Tool::PointLight: c.light = PointLight{{}, q}; break;
    case Tool::SegmentLight: c.light = SegmentLight{{}, p, q}; break;
    case Tool::ProjectorLight: {
        ProjectorLight light;
        light.position = p;
        if (length > 1e-6f) light.direction = d.normalized();
        c.light = light;
        break;
    }
    case Tool::Select:
    case Tool::Erase:
    case Tool::Measure: break;
    }
    return c;
}

bool App::editing() const {
    return pointer.action != Pointer::Idle || ImGui::IsAnyItemActive() || ImGui::IsMouseDown(ImGuiMouseButton_Left);
}

void update_viewport(App& app, const Scene& outlined) {
    const ImGuiIO& io = ImGui::GetIO();
    Pointer& p = app.pointer;
    const Vec2 mouse = vec(io.MousePos);
    const bool over = app.view.contains(mouse) && !io.WantCaptureMouse;
    const bool keys = !io.WantTextInput && app.prompt.kind == Prompt::None;
    const bool left = over && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const bool additive = io.KeyShift || io.KeyCtrl;
    const float reach = world_length(app, kPickPixels);

    p.reveal = {};
    app.guides.clear();
    app.handles.clear();
    if (app.tool == Tool::Select) app.handles = handles_of(app.scene(), app.selection, world_length(app, 48.0f));

    // The viewport is drawn on the background draw list, outside ImGui windows.
    // A row drag owns the mouse, even over the picture. Never drop through a floating window.
    if (const ImGuiPayload* payload = ImGui::GetDragDropPayload(); payload && payload->IsDataType(kMaterialPayload)) {
        p.hovered = {};
        if (p.action != Pointer::Idle || app.comparison.active() || !app.view.contains(mouse) ||
            ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) return;
        const std::string id = static_cast<const char*>(payload->Data);
        const Material* m = find_material(app.scene(), id);
        const ObjectRef target = pick_member(outlined, pointer_world(app), reach, app.editing_group);
        if (!m) return;
        if (!target || target.kind != ObjectRef::Shape) {
            ImGui::SetTooltip("Drop %s on a shape", id.c_str());
            return;
        }
        const Selection one{{target}};
        if (const char* why = body_materials(app.scene(), one).conflict(m->kind)) {
            ImGui::SetTooltip("%s", why);
            return;
        }
        p.hovered = target;
        ImGui::SetTooltip("Give %s to %s", id.c_str(), target.id.c_str());
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            app.doc.commit();
            if (!assign_material(app.scene(), one, id)) return;
            app.doc.commit();
            app.editing_group = target.group;
            app.selection = one;
            app.inspected_material.clear();
            say(app, "Gave " + id + " to " + target.id);
        }
        return;
    }

    // The view: the wheel zooms, the middle button pans, and so does the right one when it has nothing
    // to abandon. Either makes the view a free one. A right click that goes nowhere asks for the menu.
    // (With Shift held, the wheel arrives as a sideways one.)
    if (over && io.KeyShift && (io.MouseWheel != 0.0f || io.MouseWheelH != 0.0f)) {
        scale_selected_lamps(app, std::pow(1.1f, io.MouseWheel + io.MouseWheelH));
    } else if (over && io.MouseWheel != 0.0f) {
        app.view.zoom_about(mouse, std::pow(1.15f, io.MouseWheel));
        app.free_view = true;
    }
    if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) p.panning = true;
    if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (p.action == Pointer::Idle) {
            p.panning = p.context_press = true;
            p.pressed_at = mouse;
        } else {
            abandon(app);
        }
    }
    if (p.panning) {
        if (p.context_press && (mouse - p.pressed_at).length() > kDragPixels * app.dpi) p.context_press = false;
        if (!p.context_press && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)) {
            app.view.camera.center = app.view.camera.center - Vec2{io.MouseDelta.x, -io.MouseDelta.y} / app.view.camera.zoom;
            app.free_view = true;
        }
        p.panning = ImGui::IsMouseDown(ImGuiMouseButton_Middle) || ImGui::IsMouseDown(ImGuiMouseButton_Right);
        if (!p.panning && std::exchange(p.context_press, false)) {
            // On an object that is not selected, the menu is about that object.
            p.reveal = pick_member(outlined, app.view.to_world(mouse), reach, app.editing_group);
            const ObjectRef under = selectable(p.reveal, app.editing_group);
            if (under && !app.selection.contains(under)) {
                app.inspected_material.clear();
                app.selection.set(under);
            }
            app.context_menu = true;
        }
    }
    // Ctrl+Z takes back what is under way: the last point of a line, or the whole of anything else.
    const bool undone = keys && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z);
    const bool by_points = p.action == Pointer::Place && placed_by_clicks(app.tool);
    if (keys && p.action != Pointer::Idle && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || (undone && !by_points))) abandon(app);

    const Vec2 world = app.view.to_world(mouse);
    const bool released = !ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool travelled = (mouse - p.pressed_at).length() > kDragPixels * app.dpi;

    switch (p.action) {
    case Pointer::Idle: {
        p.hovered = {};
        p.hovered_handle = -1;
        p.hovered_frame_handle = FrameHandle::None;
        if (!over) break;
        if (app.tool == Tool::Select) {
            p.hovered_handle = pick_handle(app.handles, world, reach);
            if (p.hovered_handle < 0 && app.options.frame) p.hovered_frame_handle = pick_frame_handle(app, mouse, world, reach);
        }
        if (p.hovered_handle >= 0) p.hovered = app.handles[p.hovered_handle].object;
        else if (p.hovered_frame_handle == FrameHandle::None) p.hovered = pick_member(outlined, world, reach, app.editing_group);
        if (!left) break;
        const ObjectRef under = selectable(p.hovered, app.editing_group);
        if (app.tool == Tool::Select) {
            p.reveal = p.hovered;
            app.inspected_material.clear();
        }
        p.pressed_at = mouse;
        p.pressed_world = world;
        if (app.tool == Tool::Measure) {
            p.action = Pointer::Measure;
        } else if (app.tool == Tool::Erase) {
            begin_action(app, Pointer::Erase);
            p.erased = 0;
            p.stroke_from = world;
            if (under) erase(app, {under});
        } else if (app.tool != Tool::Select) {
            p.points.assign(1, snapped(app, world));
            p.smooth.assign(1, 0);
            if (app.tool == Tool::PointLight) place(app, p.points);
            else p.action = Pointer::Place;
        } else if (p.hovered_handle >= 0) {
            p.handle = app.handles[p.hovered_handle];
            begin_action(app, Pointer::DragHandle);
        } else if (p.hovered_frame_handle != FrameHandle::None) {
            p.frame_handle = p.hovered_frame_handle;
            p.frame_before = frame_bounds(app.doc.shot);
            begin_action(app, Pointer::DragFrame);
        } else if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            // Into the group under the pointer, or out of the one being edited.
            const ObjectRef top = pick(outlined, world, reach);
            app.selection.clear();
            app.editing_group = top.kind == ObjectRef::Group ? top.id : std::string{};
        } else if (under) {
            app.selection.click(under, additive);
            if (app.selection.contains(under)) p.action = Pointer::Press;
        } else {
            p.action = Pointer::BoxSelect;
        }
        break;
    }
    case Pointer::Press:
        if (released) p.action = Pointer::Idle;
        else if (travelled) begin_gesture(app, Pointer::Move, Gesture::Move, p.pressed_world);
        break;
    case Pointer::Move:
        app.scene() = p.gesture.before;
        apply_gesture(app.scene(), p.gesture, app.selection, snapped_move(app, world));
        if (released) p.action = Pointer::Idle;
        break;
    case Pointer::DragHandle:
        drag_handle(app.scene(), p.handle, snapped(app, world));
        if (released) p.action = Pointer::Idle;
        break;
    case Pointer::DragFrame: {
        const Vec2 by = world - p.pressed_world;
        set_frame(app.doc.shot, p.frame_handle == FrameHandle::Label
                                    ? Bounds{p.frame_before.min + by, p.frame_before.max + by}
                                    : dragged_frame(p.frame_before, p.frame_handle, snapped(app, world), app.doc.shot.canvas.aspect()));
        if (released) p.action = Pointer::Idle;
        break;
    }
    case Pointer::BoxSelect:
        if (!released) break;
        p.action = Pointer::Idle;
        if (!travelled) {
            app.selection.click({}, additive);
        } else {
            const Vec2 a = p.pressed_world;
            const Bounds rect{{std::min(a.x, world.x), std::min(a.y, world.y)}, {std::max(a.x, world.x), std::max(a.y, world.y)}};
            if (!additive) app.selection.clear();
            for (const ObjectRef& ref : pick_in(outlined, rect, app.editing_group)) app.selection.add(ref);
        }
        break;
    case Pointer::Transform:
        if (keys) transform_keys(app);
        app.scene() = p.gesture.before;
        apply_gesture(app.scene(), p.gesture, app.selection,
                      p.gesture.kind == Gesture::Move ? snapped_move(app, world) : gesture_value(p.gesture, world, io.KeyShift));
        if (left || (keys && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))))
            p.action = Pointer::Idle;
        break;
    case Pointer::Place:
        if (placed_by_clicks(app.tool)) {
            const bool enter = keys && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
            if (left && closes_path(app, world)) {
                place(app, p.points, true);
            } else if (enter || (left && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))) {
                if (p.points.size() >= 2) place(app, p.points);
            } else if (left) {
                p.points.push_back(snapped(app, world));
                p.smooth.push_back(0);
                p.pressed_at = mouse;
            } else if (undone || (keys && ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
                p.points.pop_back();
                p.smooth.pop_back();
                p.pressed_at = mouse; // the point now last was not dragged at just now
                if (p.points.empty()) p.action = Pointer::Idle;
            } else if (!released && travelled) {
                p.smooth.back() = 1; // dragged at the point just placed: the outline curves past it
            }
        } else if (released) {
            // Dragged out, or clicked: then it gets a size that can be seen.
            Vec2 end = snapped(app, world);
            if (!travelled) end = p.points[0] + Vec2{world_length(app, kPlacedPixels), 0.0f};
            const Vec2 ends[2] = {p.points[0], end};
            place(app, ends);
        }
        break;
    case Pointer::Measure:
        if (released) p.action = Pointer::Idle;
        break;
    case Pointer::Erase:
        erase(app, pick_along(outlined, p.stroke_from, world, reach, app.editing_group));
        p.stroke_from = world;
        if (released) {
            p.action = Pointer::Idle;
            if (p.erased > 0) say(app, "Erased " + std::to_string(p.erased) + (p.erased == 1 ? " object" : " objects") + "; Ctrl+Z puts them back");
        }
        break;
    }
}
