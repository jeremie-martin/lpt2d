#include "tube.h"

#include "outline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

// Worked in double precision from the pieces of the line, and rounded once, into the vertices.

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kQuarter = kPi / 2.0;

struct Point {
    double x = 0.0, y = 0.0;
    Point operator+(Point o) const { return {x + o.x, y + o.y}; }
    Point operator-(Point o) const { return {x - o.x, y - o.y}; }
    Point operator*(double s) const { return {x * s, y * s}; }
};
double dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
double cross(Point a, Point b) { return a.x * b.y - a.y * b.x; }
double length(Point a) { return std::hypot(a.x, a.y); }
Point unit(Point a) { return a * (1.0 / length(a)); }
Point left_of(Point a) { return {-a.y, a.x}; }
double turn_between(Point a, Point b) { return std::atan2(cross(a, b), dot(a, b)); }

struct Fault : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct TooCoarse : Fault { // for the fit that was tried
    using Fault::Fault;
};

std::string text(const char* format, double a, double b, double c = 0.0, double d = 0.0) {
    char out[256];
    std::snprintf(out, sizeof out, format, a, b, c, d);
    return out;
}

// A piece of the line (OutlinePiece). u runs along it from 0 to 1.
struct Piece {
    Point p0, p1, p2;
    double w = 0.0; // 0: straight

    double weight(double u) const { return w == 0.0 ? 1.0 : (1.0 - u) * (1.0 - u) + 2.0 * w * u * (1.0 - u) + u * u; }
    Point at(double u) const {
        if (w == 0.0) return p0 + (p2 - p0) * u;
        return (p0 * ((1.0 - u) * (1.0 - u)) + p1 * (2.0 * w * u * (1.0 - u)) + p2 * (u * u)) * (1.0 / weight(u));
    }
    Point along(double u) const { // half the derivative times the squared weight
        if (w == 0.0) return p2 - p0;
        return (p1 - p0) * (w * (1.0 - u) * (1.0 - u)) + (p2 - p0) * (u * (1.0 - u)) + (p2 - p1) * (w * u * u);
    }
    double curvature(double u) const { // positive to the left
        if (w == 0.0) return 0.0;
        return 0.5 * w * cross(p1 - p0, p2 - p0) * std::pow(weight(u) / length(along(u)), 3.0);
    }
    // No point of it is nearer to p than this: it lies in the box of its three points.
    double at_least(Point p) const {
        const auto gap = [](double x, double a, double b, double c) {
            return std::max({std::min({a, b, c}) - x, x - std::max({a, b, c}), 0.0});
        };
        const Point middle = w == 0.0 ? p0 : p1;
        return std::hypot(gap(p.x, p0.x, middle.x, p2.x), gap(p.y, p0.y, middle.y, p2.y));
    }
    // Where on it, between two places, the point nearest to p is.
    double nearest(Point p, double from = 0.0, double to = 1.0) const {
        if (w == 0.0) return std::clamp(dot(p - p0, p2 - p0) / dot(p2 - p0, p2 - p0), from, to);
        constexpr int kSteps = 16;
        int best = 0;
        double least = std::numeric_limits<double>::max();
        const double step = (to - from) / kSteps;
        for (int i = 0; i <= kSteps; ++i)
            if (const double d = length(at(from + step * i) - p); d < least) best = i, least = d;
        // The distance falls before it and grows after it: the sign of the slope, halved down.
        double lo = from + step * std::max(best - 1, 0), hi = from + step * std::min(best + 1, kSteps);
        for (int i = 0; i < 50; ++i) {
            const double middle = 0.5 * (lo + hi);
            (dot(at(middle) - p, along(middle)) < 0.0 ? lo : hi) = middle;
        }
        return 0.5 * (lo + hi);
    }
};

// Part of the line between two corners, or all of it. `ahead[i]` is the direction of the line
// where piece i starts and, the last of them, where the last ends: one direction where two meet.
struct Run {
    std::vector<Piece> pieces;
    std::vector<Point> ahead;
};

double distance(const std::vector<Piece>& pieces, Point p) {
    double least = std::numeric_limits<double>::max();
    for (const Piece& piece : pieces)
        if (piece.at_least(p) < least) least = std::min(least, length(piece.at(piece.nearest(p)) - p));
    return least;
}

// A side of the bar: from `start`, piece after piece, each past its controls (none: straight) to its end.
struct Side {
    struct Step {
        std::vector<Point> controls;
        Point end;
    };
    Point start;
    std::vector<Step> steps;

    void arc(Point centre, double radius, Point from, double sweep, Point end) { // from: the direction it starts in
        const int parts = std::max(1, (int)std::ceil(std::abs(sweep) / kQuarter - 1e-9));
        const double part = sweep / parts, reach = radius / std::cos(0.5 * part), first = std::atan2(from.y, from.x);
        Step step{{}, end};
        for (int i = 0; i < parts; ++i) {
            const double angle = first + (i + 0.5) * part;
            step.controls.push_back(centre + Point{std::cos(angle), std::sin(angle)} * reach);
        }
        steps.push_back(std::move(step));
    }
    Side reversed() const {
        Side out{steps.empty() ? start : steps.back().end, {}};
        for (size_t i = steps.size(); i-- > 0;)
            out.steps.push_back({{steps[i].controls.rbegin(), steps[i].controls.rend()}, i > 0 ? steps[i - 1].end : start});
        return out;
    }
    void write(std::vector<PathVertex>& out, const std::string& surface, bool last = true) const {
        const auto sharp = [&](Point p) { out.push_back({{(float)p.x, (float)p.y}, 0.0f, false, surface}); };
        sharp(start);
        for (size_t i = 0; i < steps.size(); ++i) {
            for (Point p : steps[i].controls) out.push_back({{(float)p.x, (float)p.y}, 0.0f, true, surface});
            if (last || i + 1 < steps.size()) sharp(steps[i].end);
        }
    }
};

struct Builder {
    double half;  // the thickness
    double share; // of the tolerance the fit may take: what is left is for the rounding of the vertices

    // The conic from beside one place of a piece of the line to beside another, that leaves and
    // arrives as the side does and has the weight a path gives it, if it is near enough to the side.
    std::optional<Piece> fitted(const Piece& piece, double u0, double u1, Point ahead0, Point ahead1, double side) const {
        const Point start = piece.at(u0) + left_of(ahead0) * (side * half), end = piece.at(u1) + left_of(ahead1) * (side * half);
        const double turn = turn_between(ahead0, ahead1), sine = std::sin(turn);
        const double reach = cross(end - start, ahead1) / sine, rest = cross(ahead0, end - start) / sine;
        if (!(std::abs(turn) < 1.6) || !(reach > 0.0) || !(rest > 0.0)) return std::nullopt;
        const Piece fit{start, start + ahead0 * reach, end, std::cos(0.5 * turn)};
        for (int i = 1; i < 8; ++i) {
            const double v = i / 8.0;
            const Point p = fit.at(v);
            const double u = piece.nearest(p, u0, u1);
            if (std::abs(length(p - piece.at(u)) - half) > share * kTubeTolerance * 2.0 * half ||
                std::abs(turn_between(piece.along(u), fit.along(v))) > share * kTubeTurnTolerance)
                return std::nullopt;
        }
        return fit;
    }

    // One piece of the line offset to its left (side 1) or right (-1), from u0 to u1: in arcs as
    // long as they can be, a short one having hardly a direction once its ends are rounded.
    void offset(const Piece& piece, double u0, double u1, Point ahead0, Point ahead1, double side, Side& out) const {
        const auto beside = [&](double u, Point ahead) { return piece.at(u) + left_of(ahead) * (side * half); };
        const auto ahead = [&](double u) { return u == u0 ? ahead0 : u == u1 ? ahead1 : unit(piece.along(u)); };
        if (piece.w == 0.0 || std::abs(turn_between(ahead0, ahead1)) < 1e-9) { // straight, if only to rounding
            out.steps.push_back({{}, beside(u1, ahead1)});
            return;
        }
        for (int i = 0; i <= 64; ++i) {
            const double u = u0 + (u1 - u0) * i / 64.0, bend = side * piece.curvature(u);
            if (bend * half >= 1.0) {
                const Point p = piece.at(u);
                throw Fault(text("the line bends on a radius of %.4g near (%.4g, %.4g), and its inner side needs more than "
                                 "half the thickness, %.4g", 1.0 / bend, p.x, p.y, half));
            }
        }
        const auto fit = [&](double from, double to) { return fitted(piece, from, to, ahead(from), ahead(to), side); };
        std::vector<double> places{u0};
        while (places.back() < u1) {
            const double from = places.back();
            double lo = from, hi = u1;
            if (!fit(from, u1)) {
                for (int i = 0; i < 12; ++i) {
                    const double middle = 0.5 * (lo + hi);
                    (fit(from, middle) ? lo : hi) = middle;
                }
                if (lo == from) lo = u1; // nothing fits, not even the least of it: the proof will say so
            } else {
                lo = u1;
            }
            places.push_back(lo);
        }
        // The last one is what was left over: it takes as much of the one before it as makes the two alike, or can.
        if (const size_t n = places.size(); n > 2)
            for (double taken : {0.5, 0.35, 0.2, 0.1}) {
                const double from = places[n - 3], middle = places[n - 2] + (0.5 * (from + u1) - places[n - 2]) * 2.0 * taken;
                if (middle >= places[n - 2] || !fit(from, middle) || !fit(middle, u1)) continue;
                places[n - 2] = middle;
                break;
            }
        for (size_t i = 1; i < places.size(); ++i) {
            const std::optional<Piece> arc = fit(places[i - 1], places[i]);
            Side::Step step{{}, beside(places[i], ahead(places[i]))};
            if (arc) step.controls.push_back(arc->p1);
            out.steps.push_back(std::move(step));
        }
    }

    // The side of a run from one place along it to another, in pieces: 2.5 is the middle of the third.
    Side side_of(const Run& run, double from, double to, double side) const {
        const auto ahead = [&](double t) {
            const double whole = std::floor(t);
            return t == whole ? run.ahead[(size_t)whole] : unit(run.pieces[(size_t)whole].along(t - whole));
        };
        Side out;
        const size_t first = std::min((size_t)from, run.pieces.size() - 1);
        out.start = run.pieces[first].at(from - (double)first) + left_of(ahead(from)) * (side * half);
        for (size_t i = first; i < run.pieces.size() && (double)i < to; ++i) {
            const double a = std::max(from, (double)i), b = std::min(to, (double)i + 1.0);
            offset(run.pieces[i], a - (double)i, b - (double)i, ahead(a), ahead(b), side, out);
        }
        return out;
    }

    // Outside a corner that hardly turns, between straight pieces, their sides meet in a point that is
    // no farther from the corner than the tolerance allows: there is no need of an arc too short to
    // have a direction once its ends are rounded. Moves `at` there.
    bool mitre(const Run& before, const Run& after, double turn, double side, Point& at) const {
        if (before.pieces.back().w != 0.0 || after.pieces.front().w != 0.0) return false;
        const double over = 1.0 / std::cos(0.5 * turn);
        if (half * (over - 1.0) > 0.5 * kTubeTolerance * 2.0 * half) return false;
        at = after.pieces.front().p0 + left_of(unit(before.ahead.back() + after.ahead.front())) * (side * half * over);
        return true;
    }

    // Inside a corner the sides of the two runs that meet there end where they cross: where the side
    // of one is as far from the other run as from its own. How much of `run` that takes from the
    // corner, which is its end or its start.
    double cut(const Run& run, bool at_end, const Run& other, double side) const {
        const double all = (double)run.pieces.size();
        const auto clear = [&](double back) {
            const double t = at_end ? all - back : back;
            const size_t i = std::min((size_t)t, run.pieces.size() - 1);
            const Piece& piece = run.pieces[i];
            const double u = t - (double)i;
            return distance(other.pieces, piece.at(u) + left_of(unit(piece.along(u))) * (side * half)) >= half;
        };
        constexpr int kSteps = 16; // to a piece
        for (int i = 1; i <= kSteps * (int)run.pieces.size(); ++i) {
            double hi = (double)i / kSteps, lo = hi - 1.0 / kSteps;
            if (!clear(hi)) continue;
            for (int k = 0; k < 50; ++k) {
                const double middle = 0.5 * (lo + hi);
                (clear(middle) ? hi : lo) = middle;
            }
            return 0.5 * (lo + hi);
        }
        const Point corner = at_end ? run.pieces.back().p2 : run.pieces.front().p0;
        throw Fault(text("the line is too short beside its corner at (%.4g, %.4g) for a thickness of %.4g", corner.x, corner.y, 2.0 * half));
    }
};

Outline line_of(const Shape& shape) {
    if (const Circle* c = std::get_if<Circle>(&shape)) return trace_outline(Arc{{}, c->center, c->radius, 0.0f, TWO_PI, {}});
    if (const Ellipse* e = std::get_if<Ellipse>(&shape))
        return std::get<Outline>(trace_shape(Arc{{}, {}, 1.0f, 0.0f, TWO_PI, {}}, {e->center, e->rotation, {e->semi_a, e->semi_b}}));
    return trace_outline(shape);
}

// ─── Proof ──────────────────────────────────────────────────────────────
//
// What is promised is shown of the outline as it is traced, of all of it and not of samples: a
// conic arc lies in the triangle of its three points, and no farther from its chord than p1 is
// times w / (1 + w), so that a bound holds for the whole of a stretch, and a stretch for which it
// says nothing yet is halved.

struct Weighted { // a point times its weight
    double x, y, w;
    Point at() const { return {x / w, y / w}; }
};
Weighted blend(Weighted a, double s, Weighted b, double t) { return {a.x * s + b.x * t, a.y * s + b.y * t, a.w * s + b.w * t}; }

struct Stretch { // of a piece, by the three points of its own
    Weighted a, b, c;

    static Stretch of(const Piece& p) {
        if (p.w == 0.0) return {{p.p0.x, p.p0.y, 1.0}, {0.5 * (p.p0.x + p.p2.x), 0.5 * (p.p0.y + p.p2.y), 1.0}, {p.p2.x, p.p2.y, 1.0}};
        return {{p.p0.x, p.p0.y, 1.0}, {p.p1.x * p.w, p.p1.y * p.w, p.w}, {p.p2.x, p.p2.y, 1.0}};
    }
    Weighted mixed(double s, double t) const {
        return blend(blend(a, (1.0 - s) * (1.0 - t), b, s * (1.0 - t) + t * (1.0 - s)), 1.0, c, s * t);
    }
    Stretch part(double from, double to) const { return {mixed(from, from), mixed(from, to), mixed(to, to)}; }
    std::pair<Stretch, Stretch> halves() const { return {part(0.0, 0.5), part(0.5, 1.0)}; }
    std::array<Point, 3> points() const { return {a.at(), b.at(), c.at()}; }
    // No point of it is farther from its chord than this.
    double rise() const {
        const Point p = a.at(), along = c.at() - p, to = b.at() - p;
        const double all = dot(along, along);
        const double off = length(to - along * (all > 0.0 ? std::clamp(dot(to, along) / all, 0.0, 1.0) : 0.0));
        const double w = b.w / std::sqrt(a.w * c.w);
        return off * w / (1.0 + w);
    }
    // Its direction, times something positive: the coefficients of (1-u)^2, 2u(1-u) and u^2.
    std::array<Point, 3> ahead() const {
        const auto from_to = [](Weighted p, Weighted q) { return Point{p.w * q.x - q.w * p.x, p.w * q.y - q.w * p.y}; };
        return {from_to(a, b), from_to(a, c) * 0.5, from_to(b, c)};
    }
};

double to_segment(Point p, Point a, Point b) {
    const Point along = b - a;
    const double all = dot(along, along);
    return length(p - a - along * (all > 0.0 ? std::clamp(dot(p - a, along) / all, 0.0, 1.0) : 0.0));
}

double between_chords(const Stretch& one, const Stretch& other) {
    const Point a = one.a.at(), b = one.c.at(), c = other.a.at(), d = other.c.at();
    if ((cross(b - a, c - a) > 0.0) != (cross(b - a, d - a) > 0.0) && (cross(d - c, a - c) > 0.0) != (cross(d - c, b - c) > 0.0))
        return 0.0;
    return std::min({to_segment(a, c, d), to_segment(b, c, d), to_segment(c, a, b), to_segment(d, a, b)});
}

// Whether no point of the one is nearer to one of the other than `least`; what is within `trifle` of that is nearer.
bool clear_of(const Stretch& one, const Stretch& other, double least, double trifle) {
    const double gap = between_chords(one, other), a = one.rise(), b = other.rise();
    if (gap - a - b >= least) return true;
    if (gap + a + b < least || a + b < trifle) return false;
    if (a > b) {
        const auto [first, second] = one.halves();
        return clear_of(first, other, least, trifle) && clear_of(second, other, least, trifle);
    }
    const auto [first, second] = other.halves();
    return clear_of(one, first, least, trifle) && clear_of(one, second, least, trifle);
}

// Whether two stretches have no point in common: some line passes between their triangles, or
// between those of their halves.
bool apart(const Stretch& one, const Stretch& other, int splits = 80) {
    const std::array<Point, 3> p = one.points(), q = other.points();
    for (int i = 0; i < 6; ++i) {
        const std::array<Point, 3>& own = i < 3 ? p : q;
        const Point edge = own[(size_t)(i % 3 + 1) % 3] - own[(size_t)i % 3];
        for (const Point axis : {edge, left_of(edge)}) {
            const auto [p_low, p_high] = std::minmax({dot(p[0], axis), dot(p[1], axis), dot(p[2], axis)});
            const auto [q_low, q_high] = std::minmax({dot(q[0], axis), dot(q[1], axis), dot(q[2], axis)});
            if (p_high < q_low || q_high < p_low) return true;
        }
    }
    if (splits == 0) return false;
    const auto size = [](const std::array<Point, 3>& t) { return std::max(length(t[1] - t[0]), length(t[2] - t[1])); };
    const bool first = size(p) > size(q);
    const auto [a, b] = (first ? one : other).halves();
    const Stretch& whole = first ? other : one;
    return apart(a, whole, splits - 1) && apart(b, whole, splits - 1);
}

// The same of two of which the second starts where the first ends, but for that point.
bool only_joined(const Stretch& one, const Stretch& next, int splits = 40) {
    const Point p = next.a.at();
    const std::array<Point, 2> back{one.a.at() - p, one.b.at() - p}, on{next.b.at() - p, next.c.at() - p};
    const Point across = unit(unit(on[0]) + unit(on[1])) - unit(unit(back[0]) + unit(back[1]));
    if (std::max(dot(back[0], across), dot(back[1], across)) < 0.0 && std::min(dot(on[0], across), dot(on[1], across)) > 0.0)
        return true;
    if (splits == 0) return false;
    const auto [far, near] = one.halves();
    const auto [soon, later] = next.halves();
    return only_joined(near, soon, splits - 1) && apart(far, next) && apart(near, later);
}

// A piece of the outline beside the place of the line it is half the thickness from.
struct Beside {
    const Piece& side;
    const Piece& line;
    Stretch side_all, line_all;
    bool about_point; // that place is one point, an end or a corner
    double half, turn; // turn: the tangent of how far the directions may differ

    // Whether that holds between two places of the side, `u0` and `u1` being the nearest of the line.
    bool holds(double v0, double u0, double v1, double u1, int splits = 40) const {
        const double most = half * (1.0 + 2.0 * kTubeTolerance), least = half * (1.0 - 2.0 * kTubeTolerance);
        const double d0 = length(side.at(v0) - line.at(u0)), d1 = length(side.at(v1) - line.at(u1));
        if (std::max(d0, d1) > most || std::min(d0, d1) < least) return false;
        const Stretch s = side_all.part(v0, v1), l = line_all.part(u0, u1);
        bool good = std::max(d0, d1) + s.rise() + l.rise() <= most;
        std::array<Point, 3> own = s.ahead(), other = l.ahead();
        if (about_point) {
            const Point p = line.at(u0);
            const auto across = [&](Weighted q) { return left_of({q.x - p.x * q.w, q.y - p.y * q.w}); };
            other = {across(s.a), across(s.b), across(s.c)};
        } else if (!(u1 != u0)) {
            other.fill(line.along(u0));
        }
        // turn * dot - |cross| as polynomials of degree 4: positive all along if their coefficients are.
        const auto product = [&](auto&& of) {
            return std::array<double, 5>{of(own[0], other[0]), 0.5 * (of(own[0], other[1]) + of(own[1], other[0])),
                                         (of(own[0], other[2]) + 4.0 * of(own[1], other[1]) + of(own[2], other[0])) / 6.0,
                                         0.5 * (of(own[1], other[2]) + of(own[2], other[1])), of(own[2], other[2])};
        };
        const std::array<double, 5> along = product(dot), off = product(cross);
        const double way = along[0] < 0.0 ? -1.0 : 1.0; // beside the line, or back along it
        for (size_t i = 0; i < 5; ++i) {
            const bool within = turn * way * along[i] >= std::abs(off[i]);
            if (!within && (i == 0 || i == 4)) return false; // the directions at the ends
            good = good && within;
        }
        if (good || splits == 0) return good;
        const double v = 0.5 * (v0 + v1), u = about_point ? u0 : line.nearest(side.at(v));
        return holds(v0, u0, v, u, splits - 1) && holds(v, u, v1, u1, splits - 1);
    }
};

TooCoarse too_coarse(double half, Point at, double rounding) {
    return TooCoarse(text("a bar %.4g thick cannot be traced near (%.4g, %.4g): coordinates there are rounded to %.1g, which is "
                          "too coarse for its thickness or for a side that turns so tightly", 2.0 * half, at.x, at.y, rounding));
}

// That the outline of `path` as it is traced is a bar along the line, or a Fault that says where it is not.
void prove(const Path& path, const std::vector<Piece>& line, double half, size_t contours) {
    const Outline traced = trace_outline(path);
    const auto rounding_at = [](Point p) {
        const float far = (float)std::max(std::abs(p.x), std::abs(p.y));
        return (double)std::nextafter(far, INFINITY) - far;
    };
    if (traced.pieces.empty()) { // both sides were rounded to one line
        const Point at = line.front().p0;
        throw too_coarse(half, at, rounding_at(at));
    }
    std::vector<Piece> sides;
    for (const OutlinePiece& p : traced.pieces) sides.push_back({{p.p0.x, p.p0.y}, {p.p1.x, p.p1.y}, {p.p2.x, p.p2.y}, p.w});
    std::vector<Stretch> all, along;
    for (const Piece& p : sides) all.push_back(Stretch::of(p));
    for (const Piece& p : line) along.push_back(Stretch::of(p));

    const auto meets_itself = [&](Point p) {
        return Fault(text("the line comes within its thickness, %.4g, of itself near (%.4g, %.4g): the bar would run into itself",
                          2.0 * half, p.x, p.y));
    };
    const double least = half * (1.0 - 2.0 * kTubeTolerance), trifle = 1e-3 * half * kTubeTolerance;
    struct Box {
        Point low, high;
    };
    const auto box_of = [](const Piece& p) {
        const Point m = p.w == 0.0 ? p.p0 : p.p1;
        return Box{{std::min({p.p0.x, m.x, p.p2.x}), std::min({p.p0.y, m.y, p.p2.y})},
                   {std::max({p.p0.x, m.x, p.p2.x}), std::max({p.p0.y, m.y, p.p2.y})}};
    };
    const auto near = [](const Box& a, const Box& b, double reach) {
        return a.low.x - b.high.x <= reach && b.low.x - a.high.x <= reach && a.low.y - b.high.y <= reach && b.low.y - a.high.y <= reach;
    };
    std::vector<Box> boxes;
    for (const Piece& p : sides) boxes.push_back(box_of(p));
    // Throws where a place of the line is nearer to the outline than half the thickness, by the tolerance and `more`.
    const auto keep_clear = [&](double more) {
        for (size_t k = 0; k < line.size(); ++k) {
            const Box box = box_of(line[k]);
            for (size_t i = 0; i < sides.size(); ++i)
                if (near(boxes[i], box, half) && !clear_of(all[i], along[k], least - more, trifle)) throw meets_itself(sides[i].at(0.5));
        }
    };

    // Each piece is half the thickness from the place of the line it goes along, and has its direction.
    for (size_t i = 0; i < sides.size(); ++i) {
        const Point middle = sides[i].at(0.5);
        size_t nearest = 0;
        double u = 0.0, least = std::numeric_limits<double>::max();
        for (size_t k = 0; k < line.size(); ++k) {
            if (!(line[k].at_least(middle) < least)) continue;
            const double at = line[k].nearest(middle);
            if (const double d = length(line[k].at(at) - middle); d < least) least = d, nearest = k, u = at;
        }
        const Piece& own = line[nearest];
        const bool about_point = u < 1e-9 || u > 1.0 - 1e-9;
        const Point p = own.at(u), start = sides[i].p0, end = sides[i].p2;
        const double swept = std::abs(turn_between(start - p, end - p));
        // About a corner that turns little the direction turns quickly: a tenth of the way is near enough.
        const double turn = about_point && swept < 0.1 ? std::max((double)kTubeTurnTolerance, 0.1 * swept) : (double)kTubeTurnTolerance;
        const Beside beside{sides[i], own, all[i], along[nearest], about_point, half, std::tan(turn)};
        if (beside.holds(0.0, about_point ? u : own.nearest(start), 1.0, about_point ? u : own.nearest(end))) continue;
        const double rounding = rounding_at(middle);
        keep_clear(4.0 * rounding); // another part of the line may be what is wrong here
        throw too_coarse(half, middle, rounding);
    }

    // No other place of the line is nearer, and no two pieces of the outline meet but where one ends and the next starts.
    keep_clear(0.0);
    size_t first = 0;
    const std::vector<std::span<const OutlinePiece>> loops = traced.contours();
    std::vector<size_t> next(sides.size());
    for (const std::span<const OutlinePiece>& loop : loops) {
        for (size_t i = 0; i < loop.size(); ++i) next[first + i] = first + (i + 1) % loop.size();
        first += loop.size();
    }
    for (size_t i = 0; i < sides.size(); ++i)
        for (size_t j = i + 1; j < sides.size(); ++j) {
            if (!near(boxes[i], boxes[j], 0.0)) continue;
            const bool good = next[i] == j   ? only_joined(all[i], all[j])
                              : next[j] == i ? only_joined(all[j], all[i])
                                             : apart(all[i], all[j]);
            if (!good) throw meets_itself(sides[j].at(0.5));
        }
    // Sides that touch all along are gone from the outline, and with them the gap between two parts of the bar.
    if (loops.size() != contours) throw meets_itself(sides.front().p0);
}

Path build(const Shape& shape, double thickness, const TubeSurfaces& surfaces, double share) {
    if (!(thickness > 0.0) || !std::isfinite(thickness)) throw Fault("the thickness must be positive");
    if (const std::string fault = shape_fault(shape); !fault.empty()) throw Fault(fault);
    const Outline line = line_of(shape);
    std::vector<Piece> pieces;
    for (const OutlinePiece& p : line.pieces)
        if (!(p.p0 == p.p2)) pieces.push_back({{p.p0.x, p.p0.y}, {p.p1.x, p.p1.y}, {p.p2.x, p.p2.y}, p.w});
    if (pieces.empty()) throw Fault("the line has no length");
    const size_t count = pieces.size();
    const auto meet = [&](size_t i) { // a piece and the next
        const Point a = pieces[i].p2, b = pieces[(i + 1) % count].p0;
        return a.x == b.x && a.y == b.y;
    };
    for (size_t i = 0; i + 1 < count; ++i)
        if (!meet(i)) throw Fault("the line is in two parts");
    const bool closed = count > 1 && meet(count - 1); // an open line that ends where it starts is a closed one

    if (closed) {
        // An open path can close on itself in either direction. Count the turn along
        // each arc as well as at the joins, even for a ring of just two arcs.
        double turn = 0.0;
        for (size_t i = 0; i < count; ++i) {
            const Point end = pieces[i].along(1.0);
            turn += turn_between(pieces[i].along(0.0), end) + turn_between(end, pieces[(i + 1) % count].along(0.0));
        }
        if (turn < 0.0) {
            std::reverse(pieces.begin(), pieces.end());
            for (Piece& piece : pieces) std::swap(piece.p0, piece.p2);
        }
    }

    // Where the line turns by more than the rounding of its points, it has a corner.
    const auto corner = [&](size_t i) { // at the end of piece i
        const Piece &a = pieces[i], &b = pieces[(i + 1) % count];
        const auto handle = [](const Piece& p, bool end) { return length(p.w == 0.0 ? p.p2 - p.p0 : end ? p.p2 - p.p1 : p.p1 - p.p0); };
        const double rounding = 2.5e-7 * (std::abs(a.p2.x) + std::abs(a.p2.y)) / std::min(handle(a, true), handle(b, false));
        return std::abs(turn_between(a.along(1.0), b.along(0.0))) > 1e-4 + rounding;
    };
    if (closed) // starts at a corner, if it has one
        for (size_t i = 0; i < count; ++i)
            if (corner(i)) {
                std::rotate(pieces.begin(), pieces.begin() + (std::ptrdiff_t)((i + 1) % count), pieces.end());
                break;
            }
    std::vector<Run> runs(1);
    for (size_t i = 0; i < count; ++i) {
        Run& run = runs.back();
        const Point before = unit(pieces[(i + count - 1) % count].along(1.0)), after = unit(pieces[i].along(0.0));
        const bool smooth = (i > 0 || closed) && !corner((i + count - 1) % count);
        run.ahead.push_back(smooth ? unit(before + after) : after);
        run.pieces.push_back(pieces[i]);
        const bool ends = i + 1 == count;
        if (!ends && !corner(i)) continue;
        run.ahead.push_back(ends && closed && !corner(i) ? unit(unit(pieces[i].along(1.0)) + unit(pieces[0].along(0.0)))
                                                         : unit(pieces[i].along(1.0)));
        if (!ends) runs.emplace_back();
    }
    const bool cornered = closed && corner(count - 1); // where it closes

    const Builder make{0.5 * thickness, share};
    const double half = make.half;
    const auto side_of_line = [&](double side) {
        // How much of each run is cut off by the corner before it and by the one after it.
        const size_t n = runs.size();
        std::vector<double> before(n, 0.0), after(n, 0.0), turn(n, 0.0); // turn: at the end of the run
        for (size_t i = 0; i < n; ++i) {
            if (i + 1 == n && !cornered) break;
            const size_t next = (i + 1) % n;
            turn[i] = turn_between(runs[i].ahead.back(), runs[next].ahead.front());
            if (std::abs(turn[i]) > kPi - 1e-7) {
                const Point p = runs[next].pieces.front().p0;
                throw Fault(text("the line folds back on itself at (%.4g, %.4g)", p.x, p.y));
            }
            if (turn[i] * side < 0.0) continue; // the outside
            after[i] = make.cut(runs[i], true, runs[next], side);
            before[next] = make.cut(runs[next], false, runs[i], side);
        }
        Side all;
        for (size_t i = 0; i < n; ++i) {
            const double from = before[i], to = (double)runs[i].pieces.size() - after[i];
            if (!(from < to)) {
                const Point p = runs[i].pieces.front().p0;
                throw Fault(text("the line is too short between two corners near (%.4g, %.4g) for a thickness of %.4g", p.x, p.y, thickness));
            }
            Side part = make.side_of(runs[i], from, to, side);
            if (i == 0) {
                all = std::move(part);
            } else {
                // The sides of the two runs meet in one point; an arc about the corner ends where the next side starts.
                if (turn[i - 1] * side < 0.0 && make.mitre(runs[i - 1], runs[i], turn[i - 1], side, part.start))
                    all.steps.back().end = part.start;
                else if (turn[i - 1] * side < 0.0)
                    all.arc(runs[i].pieces.front().p0, half, left_of(runs[i - 1].ahead.back()) * side, turn[i - 1], part.start);
                all.steps.insert(all.steps.end(), part.steps.begin(), part.steps.end());
            }
        }
        if (cornered && turn[n - 1] * side < 0.0 && !make.mitre(runs[n - 1], runs[0], turn[n - 1], side, all.start))
            all.arc(runs[0].pieces.front().p0, half, left_of(runs[n - 1].ahead.back()) * side, turn[n - 1], all.start);
        if (closed) all.steps.back().end = all.start;
        return all;
    };

    Side right = side_of_line(-1.0);
    const Side left = side_of_line(1.0).reversed();
    Path path;
    path.closed = true;
    if (closed) {
        // Round one side, over to the other, round that, and back over the same cut.
        right.write(path.vertices, surfaces.right);
        left.write(path.vertices, surfaces.left);
    } else {
        const Run &first = runs.front(), &last = runs.back();
        // An end is two arcs with one edge between them, which has the material's own surface.
        const auto end = [&](Point centre, Point out, const Side& from, const Side& to, const std::string& before, const std::string& after) {
            Side round{from.steps.back().end, {}};
            round.arc(centre, half, out, kPi, to.start);
            const size_t begin = path.vertices.size();
            round.write(path.vertices, {}, false);
            path.vertices[begin].surface_id = before;
            path.vertices.back().surface_id = after;
        };
        right.write(path.vertices, surfaces.right, false);
        end(last.pieces.back().p2, left_of(last.ahead.back()) * -1.0, right, left, surfaces.right, surfaces.left);
        left.write(path.vertices, surfaces.left, false);
        end(first.pieces.front().p0, left_of(first.ahead.front()), left, right, surfaces.left, surfaces.right);
    }

    prove(path, pieces, half, closed ? 2 : 1);
    return path;
}

} // namespace

std::optional<Path> tube(const Shape& line, float thickness, const TubeSurfaces& surfaces, std::string* error) {
    try {
        // A closer fit takes more and shorter pieces, whose directions rounding turns more: where the one
        // in the middle is not good enough, a looser or a closer one may be.
        const auto made = [&] {
            for (double share : {0.5, 0.8})
                try {
                    return build(line, thickness, surfaces, share);
                } catch (const TooCoarse&) {
                }
            return build(line, thickness, surfaces, 0.2);
        };
        Path path = made();
        path.id = shape_id(line);
        path.material_id = shape_material_id(line);
        return path;
    } catch (const Fault& fault) {
        if (error) *error = fault.what();
        return std::nullopt;
    }
}
