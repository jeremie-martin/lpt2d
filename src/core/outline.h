#pragma once

// What a shape is traced as.
//
// Every shape except a circle and an ellipse is an outline: a chain of
// pieces, each either straight or an arc of a conic, in which each piece
// starts at the very point where the one before it ends. The tracer decides
// whether a ray crosses a piece from which side of the ray those end points
// lie on, and two pieces that share a point agree on that, so a ray can
// neither slip between them nor meet both.
//
// A conic arc is a rational quadratic Bezier curve: it runs from p0 to p2,
// leaves p0 towards p1 and arrives at p2 from p1, and the weight w of p1 says
// which conic: 1 a parabola (the ordinary quadratic Bezier), less an ellipse,
// and the sine of half the angle at p1, the weight used throughout, a circle
// when p1 is as far from p0 as from p2. A rounded corner, a circular arc and
// the curve past a smooth vertex are all this one piece.

#include "scene.h"

#include <span>
#include <variant>
#include <vector>

// Lines through points. Of a shape that is closed, what its contours enclose together is its inside.
using Contours = std::vector<std::vector<Vec2>>;

// A path before its corners are rounded, by index of the vertex each edge sets out from.
// A cut goes out and back between contours. Only the copy that starts a real edge owns
// the corner. `joined` maps each duplicate on a cut to that vertex.
struct PathContours {
    std::vector<std::vector<int>> contours;
    std::vector<int> joined;
    explicit PathContours(const Path& path);
};

struct OutlinePiece {
    Vec2 p0, p1, p2;
    float w = 0.0f; // 0 for a straight piece from p0 to p2, which leaves p1 unused
    // The surface the edges of a path give the piece at p0 and at p2: the same all along one
    // edge, and of the curve that cuts a corner those of the edges it joins. Empty: the shape's.
    std::string surface_from{}, surface_to{};
    // Where those two differ: which part of the way from the one to the other this piece is, all of
    // it unless the piece was cut (contacts.h), and, of a straight piece, the share of its length
    // before the vertex whose corner it is (docs/OUTLINES.md, "From One Surface To Another").
    float part_from = 0.0f, part_to = 1.0f, arm = 0.5f;

    bool straight() const { return w == 0.0f; }
    Vec2 at(float u) const;
    float length() const;
};

struct Outline {
    std::vector<OutlinePiece> pieces;
    // A closed outline runs counter-clockwise: its inside is on the left of every piece. It is one
    // contour, or several, one after another, where its path goes out to a hole and back along the
    // same cut: the cut is left out, and a hole's contour runs clockwise, whichever way the path does.
    bool closed = false;

    float length() const;
    // What a closed outline encloses, its holes left out: exactly, but for the rounding of its points.
    double area() const;
    // Its pieces by contour, each contour ending where it starts; all of them, for an open outline.
    std::vector<std::span<const OutlinePiece>> contours() const;
    // Points along each contour, `per_curve` to a conic arc; the first of a closed one is not repeated.
    Contours flatten(int per_curve) const;
    // The box that just holds it; with no pieces its min is above its max.
    Bounds bounds() const;
};

// The outline of a shape. Empty for a circle and an ellipse, which are traced as themselves.
//
// The corners of a path are cut by conic arcs that touch both edges
// (PathVertex in scene.h). A corner with a radius is cut where a circle of
// that radius touches them, or half way along the shorter edge if that comes
// first. A smooth corner is cut from as far along each edge as the corner at
// its other end leaves free: all the way to a sharp corner or to the end of
// an open path, up to the arc of a rounded one, and half way to another
// smooth one. So smooth corners in a row are one curve with no straight
// part, and a regular polygon of them is a circle.
Outline trace_outline(const Shape& shape);

// What a shape is traced as: a circle and an ellipse as themselves, any other as its outline.
using Traced = std::variant<Circle, Ellipse, Outline>;

// A shape as it is traced where a group's transform puts it. The transform is applied to what
// is traced and not to the shape's fields, so that an uneven scale gives the stretched shape
// exactly: a circle becomes an ellipse, and the arcs of an outline, the corners of a path among
// them, arcs of ellipses. A mirrored outline still runs counter-clockwise.
Traced trace_shape(const Shape& shape, const Transform2D& placed = {});

Bounds traced_bounds(const Traced& traced);
// What it encloses; nothing, for one that is open.
double traced_area(const Traced& traced);
