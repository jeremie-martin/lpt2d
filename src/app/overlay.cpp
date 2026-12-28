// What the viewport shows: the rendered image where it belongs in the world
// (the frame, or all the viewport sees in a free view), and over it the frame,
// the scene as the tracer meets it, the handles of the selection and whatever
// the pointer is doing.

#include "app.h"

#include "widgets.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <variant>

namespace {

struct Painter {
    ImDrawList* dl;
    const ViewTransform& view;
    float dpi;

    ImVec2 at(Vec2 world) const { return im(view.to_screen(world)); }

    void line(Vec2 a, Vec2 b, ImU32 col, float thickness = 1.0f) const { dl->AddLine(at(a), at(b), col, thickness * dpi); }

    void curve(const Curve& curve, ImU32 col, float thickness) const {
        std::vector<ImVec2> screen;
        for (const std::vector<Vec2>& points : curve.contours) {
            if (points.size() < 2) continue;
            screen.clear();
            for (Vec2 p : points) screen.push_back(at(p));
            dl->AddPolyline(screen.data(), (int)screen.size(), col, curve.closed ? ImDrawFlags_Closed : ImDrawFlags_None, thickness * dpi);
        }
    }

    void light(const Light& light, ImU32 col, float thickness) const {
        const Curve emitter = light_curve(light);
        curve(emitter, col, thickness + 1.0f);
        std::visit(overloaded{
            [&](const PointLight& l) {
                const ImVec2 c = at(l.position);
                dl->AddCircle(c, 4.0f * dpi, col, 0, thickness * dpi);
                for (int i = 0; i < 8; ++i) {
                    const float a = TWO_PI * (float)i / 8.0f;
                    const ImVec2 d{std::cos(a), std::sin(a)};
                    dl->AddLine({c.x + d.x * 7 * dpi, c.y + d.y * 7 * dpi}, {c.x + d.x * 11 * dpi, c.y + d.y * 11 * dpi}, col, thickness * dpi);
                }
            },
            [&](const SegmentLight&) {},
            [&](const NeonLight&) {},
            [&](const ProjectorLight& l) {
                // The edges of its beam, from the ends of its aperture.
                const Vec2 dir = l.direction.length_sq() > 0.0f ? l.direction.normalized() : Vec2{1, 0};
                const float reach = 40.0f * dpi / view.camera.zoom;
                for (float side : {-1.0f, 1.0f}) {
                    const float a = std::atan2(dir.y, dir.x) + side * 0.5f * l.spread;
                    const Vec2 from = l.position + dir.perp() * (side * l.source_radius);
                    line(from, from + Vec2{std::cos(a), std::sin(a)} * reach, col, thickness);
                }
                dl->AddCircleFilled(at(l.position), 2.5f * dpi, col);
            },
        }, light);
    }

    void handle(const Handle& h, bool hot) const {
        const ImVec2 c = at(h.position);
        const float r = (hot ? 6.0f : 4.5f) * dpi;
        const ImU32 fill = hot ? color::active : color::handle;
        switch (h.kind) {
        case Handle::Point:
            dl->AddRectFilled({c.x - r, c.y - r}, {c.x + r, c.y + r}, fill);
            dl->AddRect({c.x - r, c.y - r}, {c.x + r, c.y + r}, color::handle_edge, 0, 0, dpi);
            break;
        case Handle::Control: // off the outline: hollow
            dl->AddQuad({c.x, c.y - r * 1.3f}, {c.x + r * 1.3f, c.y}, {c.x, c.y + r * 1.3f}, {c.x - r * 1.3f, c.y}, fill, 1.5f * dpi);
            break;
        case Handle::Radius:
        case Handle::Angle:
        case Handle::Direction:
            dl->AddCircleFilled(c, r, fill);
            dl->AddCircle(c, r, color::handle_edge, 0, dpi);
            break;
        case Handle::Origin:
            dl->AddLine({c.x - r * 2, c.y}, {c.x + r * 2, c.y}, fill, 2.0f * dpi);
            dl->AddLine({c.x, c.y - r * 2}, {c.x, c.y + r * 2}, fill, 2.0f * dpi);
            break;
        }
    }

    void label(ImVec2 pos, const char* text, ImU32 col = IM_COL32(235, 235, 240, 255)) const {
        const ImVec2 size = ImGui::CalcTextSize(text);
        dl->AddRectFilled({pos.x - 4 * dpi, pos.y - 2 * dpi}, {pos.x + size.x + 4 * dpi, pos.y + size.y + 2 * dpi}, IM_COL32(10, 12, 16, 200), 3 * dpi);
        dl->AddText(pos, col, text);
    }
};

void draw_grid(const Painter& paint, const App& app) {
    const float step = grid_spacing(app);
    const Bounds seen = app.view.visible();
    const auto shade = [](int i) { return i == 0 ? IM_COL32(255, 255, 255, 70) : i % 5 == 0 ? IM_COL32(255, 255, 255, 36) : IM_COL32(255, 255, 255, 16); };
    for (int i = (int)std::floor(seen.min.x / step); i <= (int)std::ceil(seen.max.x / step); ++i)
        paint.line({i * step, seen.min.y}, {i * step, seen.max.y}, shade(i));
    for (int i = (int)std::floor(seen.min.y / step); i <= (int)std::ceil(seen.max.y / step); ++i)
        paint.line({seen.min.x, i * step}, {seen.max.x, i * step}, shade(i));
}

// In a free view, what the frame leaves out is darkened: it is light, but not in the picture.
void dim_outside_frame(const Painter& paint, const App& app) {
    const ImVec2 min = im(app.view.origin), max = im(app.view.origin + app.view.size);
    const Bounds frame = frame_bounds(app.doc.shot);
    const ImVec2 a = paint.at({frame.min.x, frame.max.y}), b = paint.at({frame.max.x, frame.min.y}); // top left, bottom right
    const ImU32 col = IM_COL32(8, 9, 12, 110);
    paint.dl->AddRectFilled(min, {max.x, a.y}, col);
    paint.dl->AddRectFilled({min.x, b.y}, max, col);
    paint.dl->AddRectFilled({min.x, a.y}, {a.x, b.y}, col);
    paint.dl->AddRectFilled({b.x, a.y}, {max.x, b.y}, col);
}

void draw_frame(const Painter& paint, const App& app) {
    const Bounds frame = frame_bounds(app.doc.shot);
    const Pointer& p = app.pointer;
    paint.dl->AddRect(paint.at({frame.min.x, frame.max.y}), paint.at({frame.max.x, frame.min.y}), color::frame, 0, 0, paint.dpi);
    if (app.tool != Tool::Select) return;
    const FrameHandle hot = p.action == Pointer::DragFrame ? p.frame_handle : p.hovered_frame_handle;
    const Vec2 corners[4] = {frame.min, {frame.max.x, frame.min.y}, frame.max, {frame.min.x, frame.max.y}};
    for (int i = 0; i < 4; ++i) {
        const ImVec2 c = paint.at(corners[i]);
        const float r = ((int)hot == i + 1 ? 6.0f : 4.0f) * paint.dpi;
        paint.dl->AddRectFilled({c.x - r, c.y - r}, {c.x + r, c.y + r}, color::frame);
    }
    Vec2 min, max;
    frame_label_rect(app, min, max);
    paint.dl->AddRectFilled(im(min), im(max), hot == FrameHandle::Label ? color::frame : IM_COL32(255, 180, 40, 60));
    paint.dl->AddText({min.x + 6 * paint.dpi, min.y + 3 * paint.dpi}, hot == FrameHandle::Label ? IM_COL32(20, 20, 20, 255) : color::frame,
                      frame_label(app).c_str());
}

void draw_objects(const Painter& paint, const App& app, const Scene& outlined) {
    const auto style = [&](const ObjectRef& object, ImU32 normal, ImU32& col, float& thickness) {
        const ObjectRef ref = selectable(object, app.editing_group);
        const bool is_selected = app.selection.includes(object);
        const ObjectRef* active = app.selection.active();
        const bool is_active = active && (*active == object || *active == ref);
        const bool is_hovered = object == app.pointer.hovered || (app.options.panel && app.linked.includes(object));
        if (app.tool == Tool::Erase && ref && selectable(app.pointer.hovered, app.editing_group) == ref && !ImGui::GetDragDropPayload()) {
            col = color::erase;
            thickness = 2.5f;
            return true;
        }
        col = is_hovered ? color::hovered : is_active ? color::active : is_selected ? color::selected : !ref ? color::faded : normal;
        thickness = is_hovered ? 2.25f : is_selected ? 2.0f : 1.0f;
        return app.options.outlines || is_selected || is_hovered;
    };
    for_each_placed(outlined,
        [&](const ObjectRef& object, const Traced& shape) {
            ImU32 col;
            float thickness;
            if (style(object, color::shape, col, thickness)) paint.curve(shape_curve(shape), col, thickness);
        },
        [&](const ObjectRef& object, const Light& light) {
            ImU32 col;
            float thickness;
            if (style(object, color::light, col, thickness)) {
                // A point lamp often sits in the whitest part of the picture.
                if (col == color::hovered) paint.light(light, IM_COL32(18, 24, 38, 130), thickness + 1.75f);
                paint.light(light, col, thickness);
            }
        });
}

// What a selected shape is authored as, where that is not its outline: the
// vertices of a path whose corners are cut.
void draw_scaffold(const Painter& paint, const App& app) {
    const ImU32 col = IM_COL32(255, 255, 255, 70);
    for (const ObjectRef& ref : app.selection.items) {
        const Shape* local = shape_at(app.doc.shot.scene, ref);
        if (!local) continue;
        const Shape shape = transform_shape(*local, placement(app.doc.shot.scene, ref));
        std::visit(overloaded{
            [&](const Path& p) {
                if (std::all_of(p.vertices.begin(), p.vertices.end(), [](const PathVertex& v) { return v.sharp(); }))
                    return;
                const PathContours boundary(p);
                Curve through;
                through.closed = p.closed;
                for (const auto& contour : boundary.contours) {
                    auto& points = through.contours.emplace_back();
                    for (int i : contour) points.push_back(p.vertices[i].at);
                }
                paint.curve(through, col, 1.0f);
            },
            [&](const Arc& a) { paint.line(a.center, arc_mid_point(a), col); },
            [&](const auto&) {},
        }, shape);
    }
    for (const Handle& h : app.handles)
        if (h.kind == Handle::Direction)
            if (const Light* light = light_at(app.doc.shot.scene, h.object))
                if (const auto* projector = std::get_if<ProjectorLight>(light))
                    paint.line(placement(app.doc.shot.scene, h.object).apply(projector->position), h.position, col);
}

void draw_pointer(const Painter& paint, const App& app) {
    const Pointer& p = app.pointer;
    const Vec2 world = pointer_world(app);
    char text[160];

    for (const AlignGuide& g : app.guides) {
        if (g.vertical) paint.line({g.at, g.from}, {g.at, g.to}, color::guide);
        else paint.line({g.from, g.at}, {g.to, g.at}, color::guide);
    }

    if (p.action == Pointer::BoxSelect) {
        const ImVec2 a = im(p.pressed_at), b = ImGui::GetMousePos();
        paint.dl->AddRectFilled(a, b, color::box_fill);
        paint.dl->AddRect(a, b, color::box_edge);
    }

    if (app.tool == Tool::Erase && app.view.contains(vec(ImGui::GetMousePos())) && !ImGui::GetIO().WantCaptureMouse) {
        // The eraser: a ring of its reach, and a cross.
        const ImVec2 c = ImGui::GetMousePos();
        const float r = 7.0f * paint.dpi, k = 0.5f * r;
        paint.dl->AddCircle(c, r, color::erase, 0, 1.5f * paint.dpi);
        paint.dl->AddLine({c.x - k, c.y - k}, {c.x + k, c.y + k}, color::erase, 1.5f * paint.dpi);
        paint.dl->AddLine({c.x - k, c.y + k}, {c.x + k, c.y - k}, color::erase, 1.5f * paint.dpi);
        if (p.action == Pointer::Erase && p.erased > 0) {
            std::snprintf(text, sizeof text, "%d erased", p.erased);
            paint.label({c.x + 14 * paint.dpi, c.y + 14 * paint.dpi}, text);
        } else if (p.action == Pointer::Idle && p.hovered) {
            paint.label({c.x + 14 * paint.dpi, c.y + 14 * paint.dpi}, ("Erase " + selectable(p.hovered, app.editing_group).id).c_str(), color::erase);
        }
    }

    if (p.action == Pointer::Measure) {
        const Vec2 d = world - p.pressed_world;
        paint.line(p.pressed_world, world, color::placing, 1.5f);
        std::snprintf(text, sizeof text, "%.4f   dx %.4f  dy %.4f   %.1f deg", d.length(), d.x, d.y, std::atan2(d.y, d.x) * 180.0f / PI);
        const ImVec2 at = ImGui::GetMousePos();
        paint.label({at.x + 14 * paint.dpi, at.y + 14 * paint.dpi}, text);
    }

    if (p.action == Pointer::Place) {
        // As a click here would leave it: closed, on the first point of a path.
        const bool closing = closes_path(app, world);
        std::vector<Vec2> points = p.points;
        if (!closing) points.push_back(snapped(app, world));
        const Candidate c = candidate(app, points, closing);
        if (c.shape) paint.curve(shape_curve(trace_shape(*c.shape, c.placement)), color::placing, 1.5f);
        if (c.light) paint.light(transform_light(*c.light, c.placement), color::placing, 1.5f);
        for (size_t i = 0; i < p.points.size(); ++i) {
            const bool smooth = i < p.smooth.size() && p.smooth[i] != 0;
            if (smooth) paint.dl->AddCircle(paint.at(p.points[i]), 4.0f * paint.dpi, color::placing, 0, 1.5f * paint.dpi);
            else paint.dl->AddCircleFilled(paint.at(p.points[i]), 3.0f * paint.dpi, color::placing);
        }
        if (closing) paint.dl->AddCircle(paint.at(p.points.front()), 7.0f * paint.dpi, color::placing, 0, 1.5f * paint.dpi);
    }

    if (p.action == Pointer::Transform || p.action == Pointer::Move) {
        const Gesture& g = p.gesture;
        const GestureValue v = gesture_value(g, world, ImGui::GetIO().KeyShift);
        const char* axis = g.only_x ? "  along X" : g.only_y ? "  along Y" : "";
        if (g.kind != Gesture::Move) {
            const ImVec2 c = paint.at(g.pivot);
            paint.dl->AddCircle(c, 5.0f * paint.dpi, color::pivot, 0, 1.5f * paint.dpi);
            paint.line(g.pivot, world, color::pivot);
        }
        if (g.kind == Gesture::Move) {
            // What was applied, snapping included: where the selection is now against where it was.
            const auto now = selection_bounds(app.doc.shot.scene, app.selection);
            const Vec2 moved = now && p.moving ? now->min - p.moving->min : v.delta;
            std::snprintf(text, sizeof text, "Move  dx %.4f  dy %.4f%s", moved.x, moved.y, axis);
        } else if (g.kind == Gesture::Rotate) {
            std::snprintf(text, sizeof text, "Rotate  %.2f deg", v.angle * 180.0f / PI);
        } else {
            std::snprintf(text, sizeof text, "Scale  %.3f%s", std::max(v.factor.x, v.factor.y), axis);
        }
        std::string line = text;
        if (!g.typed.empty()) line += "   [" + g.typed + "]";
        if (p.action == Pointer::Transform) line += "    X / Y: axis   digits: value   click or Enter: accept   Esc: abandon";
        paint.label({app.view.origin.x + 12 * paint.dpi, app.view.origin.y + 12 * paint.dpi}, line.c_str());
    }
}

// Lines of text in the viewport's corner: what mode the editor is in, when it is not the plain one.
void draw_notes(const Painter& paint, const App& app) {
    float y = app.view.origin.y + 12 * paint.dpi;
    const float x = app.view.origin.x + 12 * paint.dpi;
    const auto note = [&](const std::string& text, ImU32 col = IM_COL32(235, 235, 240, 255)) {
        paint.label({x, y}, text.c_str(), col);
        y += ImGui::GetTextLineHeight() + 8 * paint.dpi;
    };
    const Pointer& p = app.pointer;
    if (p.action == Pointer::Transform || p.action == Pointer::Move) y += ImGui::GetTextLineHeight() + 8 * paint.dpi;
    if (app.tool != Tool::Select) note(std::string(tool_name(app.tool)) + ":  " + tool_hint(app.tool) + "     Esc: back to Select");
    if (!app.editing_group.empty()) note("Editing the members of " + app.editing_group + "     double click empty space to leave");
    const ImU32 warn = ImGui::ColorConvertFloat4ToU32(color::warning);
    if (app.visibility.solo) note("Preview shows only the light of " + app.visibility.solo->name() + "; the shot is saved and exported whole", warn);
    else if (app.visibility.filters())
        note("Preview hides " + std::to_string(app.visibility.hidden.size()) + " object(s); the shot is saved and exported whole", warn);
    if (app.options.preview.paused && !app.preview.complete()) note("Preview paused     Space: go on");
    if (app.free_view) {
        // Bottom left, out of the way: where one is, and the way back.
        const char* text = "Free view     0: back to the frame";
        paint.label({x, app.view.origin.y + app.view.size.y - ImGui::GetTextLineHeight() - 12 * paint.dpi}, text, IM_COL32(170, 175, 190, 255));
    }
}

void draw_comparison(const Painter& paint, const App& app) {
    const auto& comparison = app.comparison;
    const auto& reference = app.reference;
    const bool solo = reference_only() && reference.texture();
    CompareView view = comparison.view;
    const bool both = reference.texture() && !solo;
    const Vec2 origin = app.view.origin, size = app.view.size;
    const Vec2 area = app.free_view ? size : app.frame_area;
    const float current_aspect = app.free_view ? size.x / size.y : app.doc.shot.canvas.aspect();
    const float other_aspect = app.free_view || !reference.texture() ? current_aspect : reference.aspect();
    if (!both) view.side_by_side(false, area, current_aspect);
    const float divider = both ? (view.paired ? 0.5f : view.split) * size.x : 0.0f;
    const float s = paint.dpi;
    const auto picture = [&](unsigned texture, float aspect, bool current) {
        const Bounds box = view.picture(size, area, aspect, current);
        const Vec2 start = origin + Vec2{current ? divider : 0, 0};
        const Vec2 end = origin + Vec2{current || solo ? size.x : divider, size.y};
        paint.dl->PushClipRect(im(start), im(end), true);
        paint.dl->AddImage(ImTextureRef((ImTextureID)texture), im(origin + box.min), im(origin + box.max), {0, 1}, {1, 0});
        paint.dl->PopClipRect();
    };
    if (reference.texture()) picture(reference.texture(), other_aspect, false);
    if (!solo && app.preview.texture()) picture(app.preview.texture(), current_aspect, true);

    const float x = origin.x + divider;
    if (both) {
        paint.dl->AddLine({x, origin.y}, {x, origin.y + size.y}, IM_COL32(12, 14, 18, 210), 3 * s);
        if (!view.paired) {
            const float y = origin.y + size.y / 2;
            const ImU32 ink = comparison.wiping ? color::active : color::handle;
            paint.dl->AddLine({x, origin.y}, {x, origin.y + size.y}, ink, s);
            paint.dl->AddCircleFilled({x, y}, 13 * s, color::backdrop);
            paint.dl->AddCircle({x, y}, 13 * s, ink, 0, s);
            for (float side : {-1.0f, 1.0f})
                paint.dl->AddTriangleFilled({x + side * 8 * s, y}, {x + side * 3 * s, y - 4 * s},
                                            {x + side * 3 * s, y + 4 * s}, ink);
        }
    }
    std::string name = std::filesystem::path(comparison.path).filename();
    if (comparison.path == app.doc.path) name += comparison.last_saved ? "   Last saved" : "   On disk";
    if (!reference.complete()) name += "   Rendering " + std::to_string((int)(100 * reference.progress())) + "%";
    const float width = size.x * 0.5f - 28 * s;
    // Keep names close to the pictures even when two wide frames sit in tall panes.
    const auto label = [&](const std::string& text, bool current, float aspect, ImU32 ink) {
        const Bounds box = view.picture(size, area, aspect, current);
        const std::string caption = file_caption(text, width);
        const float length = ImGui::CalcTextSize(caption.c_str()).x;
        const float inset = std::clamp((view.pane_size(size).x - (box.max.x - box.min.x)) / 2,
                                       12 * s, std::max(12 * s, size.x / 2 - length - 10 * s));
        const float left = current ? size.x - inset - length : inset;
        const float top = std::clamp(box.min.y - ImGui::GetTextLineHeight() - 9 * s, 12 * s, std::max(12 * s, size.y - 24 * s));
        paint.label({origin.x + left, origin.y + top}, caption.c_str(), ink);
    };
    label(name, false, other_aspect, ImGui::GetColorU32(color::guide_text));
    if (!solo) {
        std::string current = shot_name(app) + (app.doc.modified() ? " *" : "") + "   Current";
        if (app.visibility.filters()) current += " (filtered)";
        label(current, true, current_aspect, color::active);
    }
}

} // namespace

void draw_viewport(App& app, const Scene& outlined) {
    const ViewTransform& view = app.view;
    const Painter paint{ImGui::GetBackgroundDrawList(), view, app.dpi};
    paint.dl->PushClipRect(im(view.origin), im(view.origin + view.size));
    paint.dl->AddRectFilled(im(view.origin), im(view.origin + view.size), color::backdrop);
    if (app.comparison.active()) {
        draw_comparison(paint, app);
        paint.dl->PopClipRect();
        return;
    }
    if (const unsigned texture = app.preview.texture()) {
        const Bounds image = app.preview.image_bounds();
        // The texture's first row is the bottom of the image.
        paint.dl->AddImage(ImTextureRef((ImTextureID)texture), paint.at({image.min.x, image.max.y}), paint.at({image.max.x, image.min.y}),
                           {0, 1}, {1, 0});
    }
    if (app.free_view && app.options.dim_outside) dim_outside_frame(paint, app);
    if (app.options.grid) draw_grid(paint, app);
    if (app.options.frame) draw_frame(paint, app);
    draw_objects(paint, app, outlined);
    draw_scaffold(paint, app);
    const int hot = app.pointer.action == Pointer::DragHandle ? -2 : app.pointer.hovered_handle;
    for (int i = 0; i < (int)app.handles.size(); ++i) {
        const Handle& h = app.handles[i];
        const bool dragged = hot == -2 && h.object == app.pointer.handle.object && h.kind == app.pointer.handle.kind && h.index == app.pointer.handle.index;
        paint.handle(h, dragged || i == hot);
    }
    draw_pointer(paint, app);
    draw_notes(paint, app);
    paint.dl->PopClipRect();
}
