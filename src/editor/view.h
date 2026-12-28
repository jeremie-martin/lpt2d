#pragma once

// Where the editor looks: a pan and a zoom over the world, and the mapping
// between world and window coordinates. Unrelated to the shot's camera.

#include "scene.h"

#include <algorithm>

struct ViewCamera {
    Vec2 center{0, 0};
    float zoom = 1.0f; // window pixels per world unit

    void fit(const Bounds& bounds, float width, float height) {
        const Vec2 size{std::max(bounds.max.x - bounds.min.x, 1e-3f), std::max(bounds.max.y - bounds.min.y, 1e-3f)};
        center = (bounds.min + bounds.max) * 0.5f;
        zoom = std::min(width / size.x, height / size.y);
    }
};

// Window coordinates have their origin at the top left and y pointing down.
// The view occupies the rectangle of `size` at `origin` in the window.
struct ViewTransform {
    ViewCamera camera;
    Vec2 origin{0, 0};
    Vec2 size{1, 1};

    Vec2 to_screen(Vec2 world) const {
        return {origin.x + size.x * 0.5f + (world.x - camera.center.x) * camera.zoom,
                origin.y + size.y * 0.5f - (world.y - camera.center.y) * camera.zoom};
    }
    Vec2 to_world(Vec2 screen) const {
        return {(screen.x - origin.x - size.x * 0.5f) / camera.zoom + camera.center.x,
                (origin.y + size.y * 0.5f - screen.y) / camera.zoom + camera.center.y};
    }
    bool contains(Vec2 screen) const {
        return screen.x >= origin.x && screen.y >= origin.y && screen.x < origin.x + size.x && screen.y < origin.y + size.y;
    }
    Bounds visible() const { return {to_world({origin.x, origin.y + size.y}), to_world({origin.x + size.x, origin.y})}; }
    // Show `bounds` whole, with a margin.
    void fit(const Bounds& bounds, float margin = 0.9f) {
        camera.fit(bounds, size.x * margin, size.y * margin);
    }
    // Change the zoom by `factor`, keeping the world point under `screen` where it is.
    void zoom_about(Vec2 screen, float factor) {
        const Vec2 anchor = to_world(screen);
        camera.zoom = std::clamp(camera.zoom * factor, 1e-3f, 1e7f);
        camera.center = camera.center + (anchor - to_world(screen));
    }
};

// Comparison inspects two already rendered pictures. Coordinates are relative
// to the pane, so either side can drive the same zoom and pan without retracing.
struct CompareView {
    bool paired = false;
    float split = 0.5f;
    float zoom = 1.0f;
    Vec2 pan{};

    Vec2 pane_size(Vec2 size) const { return {paired ? size.x * 0.5f : size.x, size.y}; }

    void zoom_about(Vec2 mouse, Vec2 size, float factor) {
        const Vec2 pane = pane_size(size);
        if (paired && mouse.x >= pane.x) mouse.x -= pane.x;
        const float next = std::clamp(zoom * factor, 1.0f, 64.0f);
        const Vec2 anchor = mouse - pane * 0.5f;
        pan = next == 1.0f ? Vec2{} : anchor - (anchor - pan) * (next / zoom);
        zoom = next;
    }

    float fitted_height(Vec2 area, float aspect) const {
        return std::min(pane_size(area).x / aspect, area.y);
    }

    // Keep the same detail centred when going between a half and a whole pane.
    void side_by_side(bool on, Vec2 area, float aspect) {
        if (paired == on) return;
        const float before = fitted_height(area, aspect);
        paired = on;
        if (before > 0) pan = pan * (fitted_height(area, aspect) / before);
    }

    // Both images are fitted to the same pane and clipped to their own side.
    Bounds picture(Vec2 size, Vec2 area, float aspect, bool right) const {
        const Vec2 pane = pane_size(size);
        const Vec2 center = pane * 0.5f + pan + Vec2{paired && right ? pane.x : 0.0f, 0.0f};
        const float height = fitted_height(area, aspect) * zoom;
        const Vec2 half = Vec2{aspect, 1.0f} * (0.5f * height);
        return {center - half, center + half};
    }
};
