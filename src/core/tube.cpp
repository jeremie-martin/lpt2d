#include "tube.h"

#include "outline.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

// Worked in double precision from the pieces of the line, and rounded once, into the vertices.

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEighth = kPi / 4.0;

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
        const int parts = std::max(1, (int)std::ceil(std::abs(sweep) / kEighth - 1e-9));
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
    void write(std::vector<PathVertex>& out, bool last = true) const {
        const auto sharp = [&](Point p) { out.push_back({{(float)p.x, (float)p.y}}); };
        sharp(start);
        for (size_t i = 0; i < steps.size(); ++i) {
            for (Point p : steps[i].controls) out.push_back({{(float)p.x, (float)p.y}, 0.0f, true});
            if (last || i + 1 < steps.size()) sharp(steps[i].end);
        }
    }
};

struct Builder {
    double half; // the thickness

    // One piece of the line offset to its left (side 1) or right (-1), from u0 to u1.
    void offset(const Piece& piece, double u0, double u1, Point ahead0, Point ahead1, double side, Side& out, int depth = 0) const {
        const Point end = piece.at(u1) + left_of(ahead1) * (side * half);
        if (piece.w == 0.0) {
            out.steps.push_back({{}, end});
            return;
        }
        const Point start = piece.at(u0) + left_of(ahead0) * (side * half);
        for (int i = 0; i <= 8; ++i) {
            const double u = u0 + (u1 - u0) * i / 8.0, bend = side * piece.curvature(u);
            if (bend * half > 0.999) {
                const Point p = piece.at(u);
                throw Fault(text("the line bends on a radius of %.4g near (%.4g, %.4g), and its inner side needs more than "
                                 "half the thickness, %.4g", 1.0 / bend, p.x, p.y, half));
            }
        }
        // The conic that leaves and arrives as the side does, of the weight a path gives it.
        const double turn = turn_between(ahead0, ahead1), sine = std::sin(turn);
        const double reach = cross(end - start, ahead1) / sine, rest = cross(ahead0, end - start) / sine;
        const bool splits = depth < 16;
        if (std::abs(turn) < 1.2 && reach > 0.0 && rest > 0.0) {
            const Piece fitted{start, start + ahead0 * reach, end, std::cos(0.5 * turn)};
            bool good = true;
            for (int i = 1; i < 8 && good; ++i) {
                const double v = i / 8.0;
                const Point p = fitted.at(v);
                const double u = piece.nearest(p, u0, u1);
                // Half of what is promised, which leaves room for the rounding of the vertices.
                good = std::abs(length(p - piece.at(u)) - half) <= 0.5 * kTubeTolerance * 2.0 * half &&
                       std::abs(turn_between(piece.along(u), fitted.along(v))) <= 0.5 * kTubeTurnTolerance;
            }
            if (good || !splits) {
                out.steps.push_back({{fitted.p1}, end});
                return;
            }
        } else if (!splits || std::abs(turn) < 1e-9) {
            out.steps.push_back({{}, end}); // straight, to rounding
            return;
        }
        const double middle = 0.5 * (u0 + u1);
        const Point ahead = unit(piece.along(middle));
        offset(piece, u0, middle, ahead0, ahead, side, out, depth + 1);
        offset(piece, middle, u1, ahead, ahead1, side, out, depth + 1);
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

Path build(const Shape& shape, double thickness) {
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

    const Builder make{0.5 * thickness};
    const double half = make.half;
    const auto side_of_line = [&](double side) {
        // How much of each run is cut off by the corner before it and by the one after it.
        const size_t n = runs.size();
        std::vector<double> before(n, 0.0), after(n, 0.0), turn(n, 0.0); // turn: at the end of the run
        for (size_t i = 0; i < n; ++i) {
            if (i + 1 == n && !cornered) break;
            const size_t next = (i + 1) % n;
            turn[i] = turn_between(runs[i].ahead.back(), runs[next].ahead.front());
            if (std::abs(turn[i]) > kPi - 1e-3) {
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
                if (turn[i - 1] * side < 0.0)
                    all.arc(runs[i].pieces.front().p0, half, left_of(runs[i - 1].ahead.back()) * side, turn[i - 1], part.start);
                all.steps.insert(all.steps.end(), part.steps.begin(), part.steps.end());
            }
        }
        if (cornered && turn[n - 1] * side < 0.0)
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
        right.write(path.vertices);
        left.write(path.vertices);
    } else {
        const Run &first = runs.front(), &last = runs.back();
        right.arc(last.pieces.back().p2, half, left_of(last.ahead.back()) * -1.0, kPi, left.start);
        right.steps.insert(right.steps.end(), left.steps.begin(), left.steps.end());
        right.arc(first.pieces.front().p0, half, left_of(first.ahead.front()), kPi, right.start);
        right.write(path.vertices, false);
    }

    // The outline as it is traced has to be half the thickness from the line and nowhere nearer: it is nearer
    // where the bar meets itself. And it goes round every place of the line once: twice, where the
    // line goes over the very same places again.
    std::vector<Point> middles;
    for (const Piece& piece : pieces) middles.push_back(piece.at(0.5));
    std::vector<int> turns(pieces.size(), 0);
    for (const OutlinePiece& traced : trace_outline(path).pieces) {
        const int steps = std::clamp((int)std::ceil(8.0 * traced.length() / half), 8, 100000);
        for (int i = 0; i < steps; ++i) {
            const Vec2 at = traced.at((float)i / (float)steps);
            const Point p{at.x, at.y};
            const Vec2 then = i + 1 < steps ? traced.at((float)(i + 1) / (float)steps) : traced.p2;
            for (size_t k = 0; k < middles.size(); ++k) {
                const Point m = middles[k];
                if ((at.y > m.y) != (then.y > m.y) && (cross(Point{then.x, then.y} - p, m - p) > 0.0) == (then.y > at.y))
                    turns[k] += then.y > at.y ? 1 : -1;
            }
            const double rounding = 5e-7 * (std::abs(p.x) + std::abs(p.y));
            double least = std::numeric_limits<double>::max();
            for (const Piece& piece : pieces)
                if (piece.at_least(p) < std::min(least, half + rounding)) least = std::min(least, length(piece.at(piece.nearest(p)) - p));
            if (least < half - kTubeTolerance * thickness - rounding)
                throw Fault(text("the line comes within its thickness, %.4g, of itself near (%.4g, %.4g): the bar would run into itself",
                                 thickness, p.x, p.y));
        }
    }
    for (size_t k = 0; k < middles.size(); ++k)
        if (turns[k] != 1)
            throw Fault(text("the line goes over the same places twice near (%.4g, %.4g)", middles[k].x, middles[k].y));
    return path;
}

} // namespace

std::optional<Path> tube(const Shape& line, float thickness, std::string* error) {
    try {
        Path path = build(line, thickness);
        path.id = shape_id(line);
        path.material_id = shape_material_id(line);
        return path;
    } catch (const Fault& fault) {
        if (error) *error = fault.what();
        return std::nullopt;
    }
}
