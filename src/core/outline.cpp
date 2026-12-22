#include "outline.h"

#include "geometry.h"

#include <algorithm>
#include <cmath>
#include <variant>

namespace {

OutlinePiece line(Vec2 a, Vec2 b) { return {a, (a + b) * 0.5f, b, 0.0f}; }

bool same(Vec2 a, Vec2 b) { return a.x == b.x && a.y == b.y; }

void append_line(Outline& out, Vec2 a, Vec2 b) {
    if (!same(a, b))
        out.pieces.push_back(line(a, b));
}

Outline path_outline(const Path& authored) {
    const int n = (int)authored.vertices.size();
    Outline out;
    if (n < 2)
        return out;
    out.closed = authored.closed && n >= 3;
    const bool closed = out.closed;

    // A closed outline runs counter-clockwise.
    std::vector<PathVertex> v = authored.vertices;
    if (closed && path_signed_area2(v) <= 0.0f)
        std::reverse(v.begin(), v.end());
    const auto prev_of = [&](int i) { return (i + n - 1) % n; };
    const auto next_of = [&](int i) { return (i + 1) % n; };
    const int edges = closed ? n : n - 1; // edge i runs from v[i] to v[i + 1]

    // Each corner is cut by an arc from a point on the edge before it to a
    // point on the edge after it; `before` and `after` are how far from the
    // vertex those points are. A sharp corner is not cut, and the two ends of
    // an open path are not corners.
    enum class Corner { Sharp, Round, Smooth };
    std::vector<Corner> kind(n, Corner::Sharp);
    std::vector<float> length(n, 0.0f), before(n, 0.0f), after(n, 0.0f), weight(n, 0.0f);
    for (int i = 0; i < edges; ++i)
        length[i] = (v[next_of(i)].at - v[i].at).length();
    const auto is_corner = [&](int i) { return closed || (i > 0 && i < n - 1); };
    for (int i = 0; i < n; ++i) {
        if (!is_corner(i) || v[i].sharp())
            continue;
        const int prev = prev_of(i);
        if (!(length[prev] > 0.0f) || !(length[i] > 0.0f))
            continue;
        const Vec2 dp = (v[prev].at - v[i].at) / length[prev], dn = (v[next_of(i)].at - v[i].at) / length[i];
        const float angle = std::acos(std::clamp(dp.dot(dn), -1.0f, 1.0f)); // between the two edges
        const float turn = PI - angle;                                      // between their directions
        if (!(angle > 1e-3f) || !(turn > 1e-3f))
            continue; // a hairpin, or no corner at all
        weight[i] = std::sin(0.5f * angle);
        if (v[i].smooth) {
            kind[i] = Corner::Smooth;
        } else {
            kind[i] = Corner::Round;
            before[i] = after[i] =
                std::min({v[i].radius / std::tan(0.5f * angle), 0.5f * length[prev], 0.5f * length[i]});
        }
    }
    // A smooth corner takes all of each edge that the corner at its other end
    // leaves free, and half of an edge it shares with another smooth corner.
    for (int i = 0; i < n; ++i) {
        if (kind[i] != Corner::Smooth)
            continue;
        const int prev = prev_of(i), next = next_of(i);
        before[i] = kind[prev] == Corner::Smooth ? 0.5f * length[prev] : length[prev] - after[prev];
        after[i] = kind[next] == Corner::Smooth ? 0.5f * length[i] : length[i] - before[next];
    }
    // The two ends of an edge are computed from the same vertex pair in the
    // same way by the corners on either side, so that they meet exactly.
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
    std::vector<Vec2> start(n), end(n);
    for (int i = 0; i < n; ++i) {
        const bool cut = kind[i] != Corner::Sharp;
        start[i] = cut ? along(prev_of(i), length[prev_of(i)] - before[i]) : v[i].at;
        end[i] = cut ? along(i, after[i]) : v[i].at;
    }
    for (int i = 0; i < n; ++i) {
        if (kind[i] != Corner::Sharp)
            out.pieces.push_back({start[i], v[i].at, end[i], weight[i]});
        if (i < edges)
            append_line(out, end[i], start[next_of(i)]);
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

std::vector<Vec2> Outline::flatten(int per_curve) const {
    std::vector<Vec2> points;
    const int steps = std::max(1, per_curve);
    for (const OutlinePiece& p : pieces) {
        const int count = p.straight() ? 1 : steps;
        for (int i = 0; i < count; ++i)
            points.push_back(p.at((float)i / (float)count));
    }
    if (!closed && !pieces.empty())
        points.push_back(pieces.back().p2);
    return points;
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
