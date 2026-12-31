#include "outline.h"

#include "geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <numbers>
#include <variant>

namespace {

OutlinePiece line(Vec2 a, Vec2 b) { return {a, (a + b) * 0.5f, b, 0.0f}; }

bool same(Vec2 a, Vec2 b) { return a.x == b.x && a.y == b.y; }

void append_line(Outline& out, Vec2 a, Vec2 b, const std::string& from = {}, const std::string& to = {}, float arm = 0.5f) {
    if (same(a, b))
        return;
    out.pieces.push_back(line(a, b));
    out.pieces.back().surface_from = from;
    out.pieces.back().surface_to = to;
    out.pieces.back().arm = arm;
}

// Round each contour separately: a cut is never an arm of a corner.
void append_contour(Outline& out, const std::vector<PathVertex>& v) {
    const int n = (int)v.size();
    const bool closed = out.closed;
    const auto prev_of = [&](int i) { return (i + n - 1) % n; };
    const auto next_of = [&](int i) { return (i + 1) % n; };
    const int edges = closed ? n : n - 1; // edge i runs from v[i] to v[i + 1]

    // A corner that is not sharp is cut by an arc from a point on the edge before it to a point
    // on the edge after it. Where the cuts fall is kept per edge, as distances from its first
    // vertex: `leave` where the corner at that vertex ends, `arrive` where the corner at the next
    // one starts. A sharp corner is not cut, and the two ends of an open path are not corners.
    enum class Corner { Sharp, Round, Smooth };
    enum class Bend { Curved, Straight, Folded }; // what the two edges of a corner make of its arc
    std::vector<Corner> kind(n, Corner::Sharp);
    std::vector<Bend> bend(n, Bend::Curved);
    std::vector<float> length(n, 0.0f), leave(n, 0.0f), arrive(n, 0.0f), weight(n, 0.0f);
    for (int i = 0; i < edges; ++i)
        arrive[i] = length[i] = (v[next_of(i)].at - v[i].at).length();
    const auto is_corner = [&](int i) { return closed || (i > 0 && i < n - 1); };
    for (int i = 0; i < n; ++i) {
        if (!is_corner(i) || v[i].sharp())
            continue;
        const int prev = prev_of(i);
        if (!(length[prev] > 0.0f) || !(length[i] > 0.0f))
            continue;
        const Vec2 dp = (v[prev].at - v[i].at) / length[prev], dn = (v[next_of(i)].at - v[i].at) / length[i];
        const float turn = std::atan2(std::abs(dp.x * dn.y - dp.y * dn.x), -dp.dot(dn)); // 0: straight on
        const float angle = PI - turn;                                                   // between the two edges
        // Edges that go straight on, or fold back, leave no conic to trace. What is traced in
        // its place is what the conic tends to: the chord, or the two edges. A turn that is there
        // is traced however slight: in a mirror, a facet in its place is a stripe in the light.
        // Below 1e-5 it is the rounding of the vertices.
        bend[i] = !(turn > 1e-5f) ? Bend::Straight : !(angle > 1e-3f) ? Bend::Folded : Bend::Curved;
        weight[i] = std::sin(0.5f * angle);
        if (v[i].smooth) {
            kind[i] = Corner::Smooth;
        } else if (bend[i] == Bend::Curved) {
            kind[i] = Corner::Round;
            leave[i] = std::min({v[i].radius / std::tan(0.5f * angle), 0.5f * length[prev], 0.5f * length[i]});
            arrive[prev] = length[prev] - leave[i];
        }
    }
    // A smooth corner takes all of each edge that the corner at its other end leaves free, and
    // half of an edge it shares with another smooth corner: it starts and ends at the very
    // numbers the neighbouring corners end and start at.
    for (int e = 0; e < edges; ++e) {
        const bool first = kind[e] == Corner::Smooth, second = kind[next_of(e)] == Corner::Smooth;
        if (first && second)
            leave[e] = arrive[e] = 0.5f * length[e];
        else if (first)
            leave[e] = arrive[e];
        else if (second)
            arrive[e] = leave[e];
    }
    const auto along = [&](int edge, float from_start) {
        const Vec2 a = v[edge].at, b = v[next_of(edge)].at;
        if (from_start <= 0.0f)
            return a;
        if (from_start >= length[edge])
            return b;
        if (from_start == 0.5f * length[edge])
            return (a + b) * 0.5f;
        return a + (b - a) * (from_start / length[edge]);
    };
    for (int i = 0; i < n; ++i) {
        if (kind[i] != Corner::Sharp) {
            const Vec2 start = along(prev_of(i), arrive[prev_of(i)]), end = along(i, leave[i]);
            const std::string &before = v[prev_of(i)].surface_id, &after = v[i].surface_id;
            if (bend[i] == Bend::Curved) {
                out.pieces.push_back({start, v[i].at, end, weight[i], before, after});
            } else if (bend[i] == Bend::Straight) {
                const float first = (v[i].at - start).length(), second = (end - v[i].at).length();
                append_line(out, start, end, before, after, first / (first + second));
            } else {
                append_line(out, start, v[i].at, before, before);
                append_line(out, v[i].at, end, after, after);
            }
        }
        if (i < edges)
            append_line(out, along(i, leave[i]), along(i, arrive[i]), v[i].surface_id, v[i].surface_id);
    }
}

Outline path_outline(const Path& path) {
    Outline out;
    if (path.vertices.size() < 2) return out;
    out.closed = path.closed && path.vertices.size() >= 3;
    const PathContours boundary(path);
    Contours corners; // of each contour, before they are rounded
    for (const auto& contour : boundary.contours)
        for (auto& points = corners.emplace_back(); int i : contour) points.push_back(path.vertices[i].at);
    // Whether a contour has the inside of the path within it and not around it: one that lies in none of
    // the others, or in an even number. Contours can share a corner, so the middles of its edges say it.
    const auto holds_inside = [&](size_t c) {
        if (corners.size() == 1) return true;
        Contours others = corners;
        others.erase(others.begin() + (ptrdiff_t)c);
        const std::vector<Vec2>& own = corners[c];
        size_t within = 0;
        for (size_t i = 0; i < own.size(); ++i) within += contours_contain(others, (own[i] + own[(i + 1) % own.size()]) * 0.5f);
        return 2 * within < own.size();
    };
    for (size_t c = 0; c < boundary.contours.size(); ++c) {
        const std::vector<int>& contour = boundary.contours[c];
        std::vector<PathVertex> v;
        v.reserve(contour.size());
        for (int i : contour) v.push_back(path.vertices[i]);
        const double turns = signed_area2(corners[c], [](Vec2 p) { return p; });
        if (out.closed && (holds_inside(c) ? turns <= 0.0 : turns > 0.0)) {
            std::reverse(v.begin(), v.end());
            // An edge now sets out from what was its other end.
            const size_t n = v.size();
            for (size_t i = 0; i < n; ++i) v[i].surface_id = path.vertices[contour[(2 * n - 2 - i) % n]].surface_id;
        }
        append_contour(out, v);
    }
    return out;
}

Outline arc_outline(const Arc& arc) {
    Outline out;
    const float sweep = clamp_arc_sweep(arc.sweep);
    if (!(arc.radius > 0.0f) || !(sweep > 0.0f))
        return out;
    // In pieces of a quarter turn at most: the weight of a half turn would be zero.
    const int count = std::max(1, (int)std::ceil(sweep / (0.5f * PI) - 1e-4f));
    const float step = sweep / (float)count;
    const auto on_circle = [&](float angle, float r) {
        return arc.center + Vec2{std::cos(angle), std::sin(angle)} * r;
    };
    std::vector<Vec2> ends(count + 1);
    for (int i = 0; i <= count; ++i)
        ends[i] = on_circle(arc.angle_start + step * (float)i, arc.radius);
    if (sweep >= TWO_PI)
        ends[count] = ends[0]; // a full turn ends on the very point it starts from
    const float w = std::cos(0.5f * step);
    for (int i = 0; i < count; ++i)
        out.pieces.push_back({ends[i], on_circle(arc.angle_start + step * ((float)i + 0.5f), arc.radius / w),
                              ends[i + 1], w});
    return out;
}

} // namespace

PathContours::PathContours(const Path& path) {
    const int n = (int)path.vertices.size();
    // At a cut continue from the end of the return edge, at the same point.
    std::vector<int> jump(n, -1);
    if (path.closed) {
        using Ends = std::array<float, 4>;
        std::map<Ends, std::vector<int>> open;
        for (int i = 0; i < n; ++i) {
            const Vec2 a = path.vertices[i].at, b = path.vertices[(i + 1) % n].at;
            if (a == b) continue;
            const auto out = open.find({b.x, b.y, a.x, a.y});
            if (out == open.end() || out->second.empty()) {
                open[{a.x, a.y, b.x, b.y}].push_back(i);
            } else {
                const int other = out->second.back();
                out->second.pop_back();
                jump[i] = (other + 1) % n;
                jump[other] = (i + 1) % n;
            }
        }
    }
    joined.assign(n, -1);
    for (int first = 0; first < n; ++first) {
        if (jump[first] >= 0 || joined[first] >= 0) continue;
        auto& loop = contours.emplace_back();
        for (int i = first; joined[i] < 0;) {
            joined[i] = i;
            loop.push_back(i);
            i = (i + 1) % n;
            const int start = i;
            while (jump[i] >= 0) i = jump[i];
            for (int j = start; j != i; j = jump[j]) joined[j] = i;
        }
    }
}

Vec2 OutlinePiece::at(float u) const {
    if (straight())
        return p0 + (p2 - p0) * u;
    const float b0 = (1.0f - u) * (1.0f - u), b1 = 2.0f * u * (1.0f - u) * w, b2 = u * u;
    return (p0 * b0 + p1 * b1 + p2 * b2) / (b0 + b1 + b2);
}

float OutlinePiece::length() const {
    if (straight())
        return (p2 - p0).length();
    constexpr int kSteps = 64;
    float sum = 0.0f;
    Vec2 prev = p0;
    for (int i = 1; i <= kSteps; ++i) {
        const Vec2 cur = at((float)i / kSteps);
        sum += (cur - prev).length();
        prev = cur;
    }
    return sum;
}

float Outline::length() const {
    float sum = 0.0f;
    for (const OutlinePiece& p : pieces)
        sum += p.length();
    return sum;
}

double Outline::area() const {
    if (!closed || pieces.empty()) return 0.0;
    // From the first point: far from the origin the products of coordinates are much larger than the area.
    const Vec2 o = pieces[0].p0;
    const auto twice = [](Vec2 a, Vec2 b, Vec2 c) { // the area of a triangle, positive counter-clockwise
        return ((double)b.x - a.x) * ((double)c.y - a.y) - ((double)c.x - a.x) * ((double)b.y - a.y);
    };
    double sum = 0.0;
    for (const OutlinePiece& p : pieces) {
        sum += twice(o, p.p0, p.p2);
        if (p.straight()) continue;
        // An affine map makes the arc one of a circle, of half angle acos(w), and keeps the share of the
        // triangle of its three points that lies between it and its chord: two thirds, of a parabola.
        const double w = std::min((double)p.w, 1.0), half = std::acos(w), sine = std::sin(half);
        const double share = half > 0.01 ? (half - sine * w) * w / (sine * sine * sine) : 2.0 / 3.0 - 2.0 / 15.0 * half * half;
        sum += share * twice(p.p0, p.p1, p.p2);
    }
    return 0.5 * sum;
}

std::vector<std::span<const OutlinePiece>> Outline::contours() const {
    std::vector<std::span<const OutlinePiece>> all;
    if (!closed) {
        if (!pieces.empty()) all.emplace_back(pieces);
        return all;
    }
    for (size_t first = 0, i = 0; i < pieces.size(); ++i)
        if (same(pieces[i].p2, pieces[first].p0) || i + 1 == pieces.size()) {
            all.emplace_back(pieces.data() + first, i + 1 - first);
            first = i + 1;
        }
    return all;
}

Contours Outline::flatten(int per_curve) const {
    Contours all;
    const int steps = std::max(1, per_curve);
    for (const std::span<const OutlinePiece> contour : contours()) {
        std::vector<Vec2>& points = all.emplace_back();
        for (const OutlinePiece& p : contour) {
            const int count = p.straight() ? 1 : steps;
            for (int i = 0; i < count; ++i)
                points.push_back(p.at((float)i / (float)count));
        }
        if (!closed)
            points.push_back(contour.back().p2);
    }
    return all;
}

Bounds Outline::bounds() const {
    Bounds box{{1e30f, 1e30f}, {-1e30f, -1e30f}};
    const auto hold = [&](Vec2 p) {
        box.min = {std::min(box.min.x, p.x), std::min(box.min.y, p.y)};
        box.max = {std::max(box.max.x, p.x), std::max(box.max.y, p.y)};
    };
    for (const OutlinePiece& piece : pieces) {
        hold(piece.p0);
        hold(piece.p2);
        if (piece.straight())
            continue;
        // A coordinate of a conic arc is N(u) / D(u), two quadratics, and is furthest where
        // N'D - ND' = 0: a quadratic too, the cubes cancelling.
        const float d1 = 2.0f * (piece.w - 1.0f), d2 = -d1;
        for (const auto axis : {&Vec2::x, &Vec2::y}) {
            const float x0 = piece.p0.*axis, x1 = piece.p1.*axis, x2 = piece.p2.*axis;
            const float a0 = x0, a1 = 2.0f * (piece.w * x1 - x0), a2 = x0 - 2.0f * piece.w * x1 + x2;
            const float a = a2 * d1 - a1 * d2, b = 2.0f * (a2 - a0 * d2), c = a1 - a0 * d1;
            float roots[2];
            int count = 0;
            if (std::abs(a) > 1e-12f * (std::abs(b) + std::abs(c))) {
                const float disc = b * b - 4.0f * a * c;
                if (disc >= 0.0f) {
                    const float q = -0.5f * (b + std::copysign(std::sqrt(disc), b));
                    roots[count++] = q / a;
                    if (q != 0.0f) roots[count++] = c / q;
                }
            } else if (b != 0.0f) {
                roots[count++] = -c / b;
            }
            for (int i = 0; i < count; ++i)
                if (roots[i] > 0.0f && roots[i] < 1.0f)
                    hold(piece.at(roots[i]));
        }
    }
    return box;
}

Traced trace_shape(const Shape& shape, const Transform2D& placed) {
    const bool even = std::abs(placed.scale.x) == std::abs(placed.scale.y);
    return std::visit(overloaded{
        [&](const Circle& c) -> Traced {
            if (placed.is_identity())
                return c;
            if (even)
                return Circle{c.id, placed.apply(c.center), c.radius * std::abs(placed.scale.x), c.material_id, c.surface_id};
            return std::get<Ellipse>(transform_shape(
                Ellipse{c.id, c.center, c.radius, c.radius, 0.0f, c.material_id, c.surface_id}, placed));
        },
        [&](const Ellipse& e) -> Traced { return std::get<Ellipse>(transform_shape(e, placed)); },
        [&](const auto&) -> Traced {
            Outline out = trace_outline(shape);
            if (placed.is_identity())
                return out;
            for (OutlinePiece& piece : out.pieces)
                for (Vec2* p : {&piece.p0, &piece.p1, &piece.p2}) *p = placed.apply(*p);
            if (placed.scale.x * placed.scale.y < 0.0f) { // mirrored: run it the other way round
                std::reverse(out.pieces.begin(), out.pieces.end());
                for (OutlinePiece& piece : out.pieces) {
                    std::swap(piece.p0, piece.p2);
                    std::swap(piece.surface_from, piece.surface_to);
                    piece.arm = 1.0f - piece.arm;
                }
            }
            return out;
        },
    }, shape);
}

Bounds traced_bounds(const Traced& traced) {
    return std::visit(overloaded{
        [](const Outline& outline) { return outline.bounds(); },
        [](const auto& round) { return shape_bounds(round); },
    }, traced);
}

double traced_area(const Traced& traced) {
    return std::visit(overloaded{
        [](const Circle& c) { return std::numbers::pi * c.radius * c.radius; },
        [](const Ellipse& e) { return std::numbers::pi * e.semi_a * e.semi_b; },
        [](const Outline& outline) { return outline.area(); },
    }, traced);
}

Outline trace_outline(const Shape& shape) {
    return std::visit(overloaded{
        [](const Circle&) { return Outline{}; },
        [](const Ellipse&) { return Outline{}; },
        [](const Segment& s) {
            Outline out;
            append_line(out, s.a, s.b);
            return out;
        },
        [](const Arc& a) { return arc_outline(a); },
        [](const Path& p) { return path_outline(p); },
    }, shape);
}
