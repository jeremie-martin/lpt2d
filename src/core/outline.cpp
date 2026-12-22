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

Outline polyline(const std::vector<Vec2>& points) {
    Outline out;
    for (size_t i = 0; i + 1 < points.size(); ++i)
        append_line(out, points[i], points[i + 1]);
    return out;
}

Outline polygon_outline(const Polygon& authored) {
    const int n = (int)authored.vertices.size();
    if (n < 3)
        return polyline(authored.vertices);

    // Counter-clockwise copies of what is given per vertex.
    std::vector<Vec2> v(n);
    std::vector<float> radius(n);
    std::vector<PolygonJoinMode> join(n);
    const bool reverse = polygon_is_clockwise(authored);
    for (int i = 0; i < n; ++i) {
        const int from = reverse ? n - 1 - i : i;
        v[i] = authored.vertices[from];
        radius[i] = polygon_effective_corner_radius(authored, from);
        join[i] = polygon_effective_join_mode(authored, from);
    }

    // Each corner is cut by an arc from a point on the edge before it to a
    // point on the edge after it; `before` and `after` are how far from the
    // vertex those points are. A sharp corner is not cut.
    enum class Corner { Sharp, Round, Smooth };
    std::vector<Corner> kind(n, Corner::Sharp);
    std::vector<float> length(n), before(n, 0.0f), after(n, 0.0f), weight(n, 0.0f); // length[i]: of the edge after v[i]
    for (int i = 0; i < n; ++i)
        length[i] = (v[(i + 1) % n] - v[i]).length();
    for (int i = 0; i < n; ++i) {
        const int prev = (i + n - 1) % n;
        if (!(length[prev] > 0.0f) || !(length[i] > 0.0f))
            continue;
        const Vec2 dp = (v[prev] - v[i]) / length[prev], dn = (v[(i + 1) % n] - v[i]) / length[i];
        const float angle = std::acos(std::clamp(dp.dot(dn), -1.0f, 1.0f)); // between the two edges
        const float turn = PI - angle;                                      // between their directions
        if (!(angle > 1e-3f) || !(turn > 1e-3f))
            continue; // a hairpin, or no corner at all
        weight[i] = std::sin(0.5f * angle);
        if (radius[i] > 0.0f) {
            // Where a circle of that radius touches both edges, or the largest circle that
            // reaches no further than half way along the shorter one.
            kind[i] = Corner::Round;
            before[i] = after[i] = std::min({radius[i] / std::tan(0.5f * angle), 0.5f * length[prev], 0.5f * length[i]});
        } else if (join[i] == PolygonJoinMode::Smooth ||
                   (join[i] == PolygonJoinMode::Auto && authored.smooth_angle > 0.0f && turn <= authored.smooth_angle)) {
            kind[i] = Corner::Smooth;
        }
    }
    // A smooth corner takes all of each edge that the corner at its other end
    // leaves free, and half of an edge it shares with another smooth corner.
    for (int i = 0; i < n; ++i) {
        if (kind[i] != Corner::Smooth)
            continue;
        const int prev = (i + n - 1) % n, next = (i + 1) % n;
        before[i] = kind[prev] == Corner::Smooth ? 0.5f * length[prev] : length[prev] - after[prev];
        after[i] = kind[next] == Corner::Smooth ? 0.5f * length[i] : length[i] - before[next];
    }
    // The two ends of an edge are computed from the same vertex pair in the
    // same way by the corners on either side, so that they meet exactly.
    const auto along = [&](int edge, float from_start) {
        const Vec2 a = v[edge], b = v[(edge + 1) % n];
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
        const int prev = (i + n - 1) % n;
        start[i] = along(prev, length[prev] - before[i]);
        end[i] = along(i, after[i]);
        if (kind[i] == Corner::Sharp)
            weight[i] = 0.0f;
    }

    Outline out;
    out.closed = true;
    for (int i = 0; i < n; ++i) {
        if (weight[i] > 0.0f)
            out.pieces.push_back({start[i], v[i], end[i], weight[i]});
        append_line(out, end[i], start[(i + 1) % n]);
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

Outline path_outline(const Path& path) {
    Outline out;
    const int curves = ((int)path.points.size() - 1) / 2;
    if (curves < 1)
        return out;
    for (int i = 0; i < curves; ++i)
        out.pieces.push_back({path.points[2 * i], path.points[2 * i + 1], path.points[2 * i + 2], 1.0f});
    if (!path.closed)
        return out;
    append_line(out, path.points[2 * curves], path.points[0]);
    out.closed = true;
    // Counter-clockwise, judged on the points the curves pass through.
    float twice_area = 0.0f;
    for (const OutlinePiece& p : out.pieces)
        twice_area += p.p0.x * p.p2.y - p.p2.x * p.p0.y;
    if (twice_area < 0.0f) {
        std::reverse(out.pieces.begin(), out.pieces.end());
        for (OutlinePiece& p : out.pieces)
            std::swap(p.p0, p.p2);
    }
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
        [](const Segment& s) { return polyline({s.a, s.b}); },
        [](const Arc& a) { return arc_outline(a); },
        [](const Bezier& b) { return Outline{{{b.p0, b.p1, b.p2, 1.0f}}, false}; },
        [](const Polygon& p) { return polygon_outline(p); },
        [](const Path& p) { return path_outline(p); },
    }, shape);
}
