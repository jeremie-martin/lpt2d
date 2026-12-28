#pragma once

// Changing objects by hand: the handles of the selected objects, and moving,
// rotating and scaling the selection. Positions are in world space; members
// of a group are edited through the group's transform.

#include "objects.h"

#include <span>
#include <string>
#include <vector>

struct Handle {
    enum Kind {
        Point,     // a point the outline passes through
        Control,   // a point that shapes the outline without lying on it: a curve's control point, a cut corner
        Radius,
        Angle,     // an end of an arc
        Direction, // where a projector points
        Origin,    // a group's origin
    };
    Kind kind = Point;
    ObjectRef object;
    int index = 0;
    Vec2 position;
};

// Handles of the selected objects. `reach` is the world length at which
// handles without a natural place (a projector's direction) are held out.
std::vector<Handle> handles_of(const Scene& scene, const Selection& selection, float reach);
int pick_handle(std::span<const Handle> handles, Vec2 p, float reach);
// Move one contour point, including any duplicates where a cut joins it.
void move_vertex(Path& path, int index, Vec2 to);
void drag_handle(Scene& scene, const Handle& handle, Vec2 to);

// A move, rotation or scaling of the selection in progress. It is applied to
// the scene as it was when the gesture began, so it can be redone every frame
// from the pointer's position and abandoned by putting `before` back.
struct Gesture {
    enum Kind { None, Move, Rotate, Scale } kind = None;
    Scene before;
    Vec2 pivot;
    Vec2 start;                     // pointer position when it began
    bool only_x = false, only_y = false;
    std::string typed;              // a value typed in place of the pointer's: distance, degrees or factor

    bool active() const { return kind != None; }
};

struct GestureValue {
    Vec2 delta{0, 0};    // Move
    float angle = 0.0f;  // Rotate, radians
    Vec2 factor{1, 1};   // Scale
};

// `stepped` rounds rotations to 5 degrees and scale factors to tenths.
GestureValue gesture_value(const Gesture& gesture, Vec2 pointer, bool stepped);
void apply_gesture(Scene& scene, const Gesture& gesture, const Selection& selection, const GestureValue& value);

void translate(Shape& shape, Vec2 delta);
void translate(Light& light, Vec2 delta);

// A line along which an edge or the centre of what is being moved lines up with another object's.
struct AlignGuide {
    bool vertical = false;
    float at = 0.0f;         // x of a vertical guide, y of a horizontal one
    float from = 0.0f, to = 0.0f;
};

// The shift, no longer than `reach` per axis, that lines `moving` up with the
// nearest edge or centre among `others`, and the guides that show it.
Vec2 align(const Bounds& moving, std::span<const Bounds> others, float reach, std::vector<AlignGuide>* guides = nullptr);
