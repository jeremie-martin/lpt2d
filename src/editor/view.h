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
