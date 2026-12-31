#include "contacts.h"

#include "geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <ranges>
#include <tuple>

namespace {

struct Point {
    double x = 0.0, y = 0.0;

    Point() = default;
    Point(double px, double py) : x(px), y(py) {}
    explicit Point(Vec2 p) : x(p.x), y(p.y) {}
    Point operator+(Point o) const { return {x + o.x, y + o.y}; }
    Point operator-(Point o) const { return {x - o.x, y - o.y}; }
    Point operator*(double s) const { return {x * s, y * s}; }
    double dot(Point o) const { return x * o.x + y * o.y; }
    double length() const { return std::hypot(x, y); }
    Vec2 rounded() const { return {static_cast<float>(x), static_cast<float>(y)}; }
};

// How far off rounding can put a point of a shape: some units in the last place of its largest coordinate.
double rounding_of(const Traced& shape) {
    const Bounds box = traced_bounds(shape);
    float size = 0.0f;
    if (box.min.x <= box.max.x)
        for (const float v : {box.min.x, box.min.y, box.max.x, box.max.y}) size = std::max(size, std::abs(v));
    return 8.0 * std::numeric_limits<float>::epsilon() * size;
}

// Ends of pieces from different shapes that were meant to be one point, such as two mirrors that
// meet in a corner, differ by rounding. They are made the same point, so that the tracer treats
// the join like one within a shape. Two points of one shape are never made one: there they are two
// because its author, or tube(), has them so.
void join_ends(std::vector<Traced>& shapes, const std::vector<double>& rounding) {
    // The points where pieces of a shape end, each with all the ends that are that very point.
    struct End {
        Vec2 at;
        size_t shape;
        std::vector<Vec2*> all;
        bool joined = false;
    };
    std::vector<End> ends;
    for (size_t s = 0; s < shapes.size(); ++s) {
        Outline* outline = std::get_if<Outline>(&shapes[s]);
        if (!outline) continue;
        std::map<std::array<float, 2>, size_t> known;
        for (OutlinePiece& piece : outline->pieces)
            for (Vec2* p : {&piece.p0, &piece.p2}) {
                const auto [it, added] = known.try_emplace({p->x, p->y}, ends.size());
                if (added) ends.push_back({*p, s, {}});
                ends[it->second].all.push_back(p);
            }
    }
    const double furthest = *std::max_element(rounding.begin(), rounding.end());
    std::stable_sort(ends.begin(), ends.end(), [](const End& a, const End& b) { return a.at.x < b.at.x; });
    std::vector<size_t> here; // the shapes that have an end at the point of the one being gone through
    for (size_t i = 0; i < ends.size(); ++i) {
        if (ends[i].joined) continue;
        here.assign(1, ends[i].shape);
        for (size_t j = i + 1; j < ends.size() && ends[j].at.x - ends[i].at.x <= furthest; ++j) {
            End& other = ends[j];
            const double near = std::max(rounding[ends[i].shape], rounding[other.shape]);
            if (other.joined || other.at.x - ends[i].at.x > near || std::abs(other.at.y - ends[i].at.y) > near) continue;
            if (std::find(here.begin(), here.end(), other.shape) != here.end()) continue;
            here.push_back(other.shape);
            other.joined = true;
            for (Vec2* p : other.all) *p = ends[i].at;
        }
    }
}

// ── Circles and ellipses ──

Ellipse as_ellipse(const Traced& round) {
    if (const Ellipse* e = std::get_if<Ellipse>(&round)) return *e;
    const Circle& c = std::get<Circle>(round);
    return Ellipse{c.id, c.center, c.radius, c.radius, 0.0f, c.material_id, c.surface_id};
}

Point round_at(const Ellipse& e, double angle) {
    const double c = std::cos(e.rotation), s = std::sin(e.rotation);
    const double x = e.semi_a * std::cos(angle), y = e.semi_b * std::sin(angle);
    return {e.center.x + x * c - y * s, e.center.y + x * s + y * c};
}

// How far a point is from an ellipse, for one that is close to it.
double from_round(const Ellipse& e, Point p) {
    const double c = std::cos(e.rotation), s = std::sin(e.rotation);
    const Point d = p - Point(e.center);
    const double x = (d.x * c + d.y * s) / e.semi_a, y = (d.y * c - d.x * s) / e.semi_b;
    const double steep = 2.0 * std::hypot(x / e.semi_a, y / e.semi_b);
    return steep > 0.0 ? std::abs(x * x + y * y - 1.0) / steep : std::numeric_limits<double>::max();
}

// An ellipse as four arcs, each a quarter of a circle before it was stretched.
Outline round_outline(const Traced& round) {
    const Ellipse e = as_ellipse(round);
    Outline out;
    out.closed = true;
    std::array<Vec2, 4> ends;
    for (int i = 0; i < 4; ++i) ends[i] = round_at(e, 0.5 * PI * i).rounded();
    for (int i = 0; i < 4; ++i) {
        const Point corner = (round_at(e, 0.5 * PI * (i + 0.5)) - Point(e.center)) * std::sqrt(2.0) + Point(e.center);
        out.pieces.push_back({ends[i], corner.rounded(), ends[(i + 1) % 4], static_cast<float>(std::sqrt(0.5))});
    }
    return out;
}

// ── Pieces ──

Point piece_at(const OutlinePiece& p, double u) {
    if (p.straight()) return Point(p.p0) + (Point(p.p2) - Point(p.p0)) * u;
    const double b0 = (1.0 - u) * (1.0 - u), b1 = 2.0 * u * (1.0 - u) * p.w, b2 = u * u;
    return (Point(p.p0) * b0 + Point(p.p1) * b1 + Point(p.p2) * b2) * (1.0 / (b0 + b1 + b2));
}

// Where along a piece the point of it nearest to p is, for a p on the piece or its continuation:
// below 0 or above 1 beyond its ends.
constexpr float kFlat = 0.99f; // the weight of an arc that turns by a sixth of a right angle
double along_piece(const OutlinePiece& piece, Point p) {
    if (p.rounded() == piece.p0) return 0.0;
    if (p.rounded() == piece.p2) return 1.0;
    const Point a(piece.p0), c(piece.p2);
    const Point d = p - a, chord = c - a;
    double u = d.dot(chord) / chord.dot(chord);
    if (piece.straight()) return u;
    if (piece.w < kFlat) {
        // p as a mean of the three points, whose weights go as (1-u)^2, 2 w u (1-u) and u^2.
        const Point b = Point(piece.p1) - a;
        const double all = b.x * chord.y - b.y * chord.x;
        const double b2 = (b.x * d.y - b.y * d.x) / all, b1 = (d.x * chord.y - d.y * chord.x) / all;
        const double b0 = 1.0 - b1 - b2;
        // On the arc all three are positive. Beyond an end the point is on the other side of a chord.
        if (b1 < 0.0) return b0 > b2 ? -1.0 : 2.0;
        const double from_start = std::sqrt(std::max(b2, 0.0)), from_end = std::sqrt(std::max(b0, 0.0));
        u = from_start / (from_start + from_end);
    }
    // To the foot of the perpendicular, a few steps. Of an arc that hardly bends the weights would be
    // quotients of roundings, and the share of the chord is close enough to set out from.
    constexpr double kStep = 1e-4;
    for (int i = 0; i < 4; ++i) {
        const Point way = (piece_at(piece, u + kStep) - piece_at(piece, u - kStep)) * (0.5 / kStep);
        u += (p - piece_at(piece, u)).dot(way) / way.dot(way);
    }
    return u;
}

double off_piece(const OutlinePiece& piece, Point p) { return (piece_at(piece, along_piece(piece, p)) - p).length(); }

// The part of a piece from u0 to u1, whose ends are given: they are ends of other pieces.
OutlinePiece part_of(const OutlinePiece& piece, double u0, double u1, Vec2 p0, Vec2 p2) {
    OutlinePiece part = piece;
    part.p0 = p0;
    part.p2 = p2;
    const auto share = [&](double x) { return static_cast<float>(piece.part_from + (piece.part_to - piece.part_from) * x); };
    if (piece.straight()) {
        part.p1 = (p0 + p2) * 0.5f;
        part.part_from = share(u0);
        part.part_to = share(u1);
        return part;
    }
    // The tangents at the two ends meet in the polar form of the arc at u0 and u1.
    const double w = piece.w;
    const double b0 = (1.0 - u0) * (1.0 - u1), b1 = w * (u0 * (1.0 - u1) + u1 * (1.0 - u0)), b2 = u0 * u1;
    part.p1 = ((Point(piece.p0) * b0 + Point(piece.p1) * b1 + Point(piece.p2) * b2) * (1.0 / (b0 + b1 + b2))).rounded();
    const auto weight = [&](double u) { return (1.0 - u) * (1.0 - u) + 2.0 * w * u * (1.0 - u) + u * u; };
    part.w = static_cast<float>((b0 + b1 + b2) / std::sqrt(weight(u0) * weight(u1)));
    const double sine = std::sqrt(std::max(1.0 - w * w, 0.0));
    const auto turned = [&](double u) { return sine > 0.0 ? std::atan2(u * sine, 1.0 - u + u * w) / std::atan2(sine, w) : u; };
    part.part_from = share(turned(u0));
    part.part_to = share(turned(u1));
    return part;
}

struct Cut {
    double u;
    Vec2 at;
};

struct Placed {
    uint32_t shape, piece;
    Vec2 lo, hi; // a box around it
};

// The ends of `other` that lie within `piece`, which the piece is to be cut at if the two run
// along one another; nothing if they do not.
bool shared_stretch(const OutlinePiece& a, const OutlinePiece& b, double rounding, std::array<std::vector<Cut>, 2>& cuts) {
    if (a.straight() != b.straight()) return false;
    std::vector<Point> ends; // of the shared stretch: each an end of one that is on the other
    const auto look = [&](const OutlinePiece& piece, const OutlinePiece& other, std::vector<Cut>& cut) {
        for (const Vec2 p : {other.p0, other.p2}) {
            const bool shared = p == piece.p0 || p == piece.p2;
            const double u = shared ? (p == piece.p0 ? 0.0 : 1.0) : along_piece(piece, Point(p));
            if (!shared && (!(u > 0.0 && u < 1.0) || (piece_at(piece, u) - Point(p)).length() > rounding)) continue;
            if (std::none_of(ends.begin(), ends.end(), [&](Point e) { return (e - Point(p)).length() <= 2.0 * rounding; }))
                ends.push_back(Point(p));
            if (!shared) cut.push_back({u, p});
        }
    };
    std::array<std::vector<Cut>, 2> found;
    look(a, b, found[0]);
    look(b, a, found[1]);
    if (ends.size() != 2) return false; // they meet in a point or not at all
    if (!a.straight()) {
        // Two arcs can have two points in common and not be one curve.
        double lo = along_piece(a, ends[0]), hi = along_piece(a, ends[1]);
        for (const double x : {0.25, 0.5, 0.75})
            if (off_piece(b, piece_at(a, lo + (hi - lo) * x)) > rounding) return false;
    }
    for (int i = 0; i < 2; ++i) cuts[i].insert(cuts[i].end(), found[i].begin(), found[i].end());
    return true;
}

} // namespace

std::vector<Contact> find_contacts(std::vector<Traced>& shapes) {
    std::vector<Contact> contacts;
    if (shapes.empty()) return contacts;
    std::vector<double> rounding;
    for (const Traced& shape : shapes) rounding.push_back(rounding_of(shape));
    const double furthest = *std::max_element(rounding.begin(), rounding.end());
    const auto between = [&](uint32_t a, uint32_t b) { return std::max(rounding[a], rounding[b]); };

    // Circles and ellipses, against one another and against the arcs of outlines. Those an arc
    // runs along become outlines; of the others, those that are the same are contacts.
    std::vector<uint32_t> rounds;
    for (uint32_t i = 0; i < shapes.size(); ++i) {
        if (std::holds_alternative<Outline>(shapes[i])) continue;
        const Ellipse e = as_ellipse(shapes[i]);
        if (e.semi_a > 0.0f && e.semi_b > 0.0f) rounds.push_back(i);
    }
    if (!rounds.empty()) {
        // A contact needs all five samples to lie on the ellipse. Index the first
        // sample of each candidate by x, then test the survivors as before.
        struct Sample {
            Point first;
            uint32_t shape;
            const OutlinePiece* arc;
        };
        std::vector<Sample> samples;
        for (uint32_t i = 0; i < shapes.size(); ++i) {
            if (const auto* outline = std::get_if<Outline>(&shapes[i]))
                for (const auto& piece : outline->pieces)
                    if (!piece.straight()) samples.push_back({piece_at(piece, 0), i, &piece});
        }
        for (const uint32_t r : rounds)
            samples.push_back({round_at(as_ellipse(shapes[r]), 1.0), r, nullptr});
        std::ranges::sort(samples, {}, [](const Sample& s) { return s.first.x; });

        const auto candidates = [&](const Ellipse& e) {
            // In from_round, q = hypot(x,y) and b is the smaller semiaxis.
            // A match requires q² - 1 <= 2 * near * q / b, so q <= 1 + 2 * near / b.
            // Allow extra room for the float sine and cosine of the rotation.
            const double b = std::min(e.semi_a, e.semi_b);
            const double reach = std::max(e.semi_a, e.semi_b) * 1.00001 * (1.0 + 2.0 * furthest / b);
            const auto x = [](const Sample& s) { return s.first.x; };
            const auto first = std::ranges::lower_bound(samples, e.center.x - reach, {}, x);
            const auto last = std::ranges::upper_bound(first, samples.end(), e.center.x + reach, {}, x);
            return std::ranges::subrange(first, last);
        };
        const auto lies_on = [](const Ellipse& e, double near, const Sample& sample, const auto& at) {
            if (!(from_round(e, sample.first) <= near)) return false;
            for (const double u : {0.25, 0.5, 0.75, 1.0})
                if (!(from_round(e, at(u)) <= near)) return false;
            return true;
        };

        // Only original arcs participate here. A converted round must not
        // cause another conversion, nor enter the whole-ellipse comparisons.
        std::vector<bool> taken(shapes.size());
        for (const uint32_t r : rounds) {
            const Ellipse e = as_ellipse(shapes[r]);
            for (const Sample& s : candidates(e)) {
                if (s.arc && lies_on(e, between(r, s.shape), s, [&](double u) { return piece_at(*s.arc, u); })) {
                    shapes[r] = round_outline(shapes[r]);
                    taken[r] = true;
                    break;
                }
            }
        }
        for (const uint32_t r : rounds) {
            if (taken[r]) continue;
            const Ellipse e = as_ellipse(shapes[r]);
            Contact contact{{r, 0, false}};
            for (const Sample& s : candidates(e)) {
                if (s.arc || s.shape <= r || taken[s.shape]) continue;
                if (!lies_on(e, between(r, s.shape), s, [&](double u) {
                        return round_at(as_ellipse(shapes[s.shape]), 1.0 + 4.0 * u);
                    })) continue;
                taken[s.shape] = true;
                contact.push_back({s.shape, 0, false});
            }
            if (contact.size() > 1) {
                std::ranges::sort(contact, {}, &TouchingPiece::shape);
                contacts.push_back(std::move(contact));
            }
        }
    }

    join_ends(shapes, rounding);

    // The pieces from left to right, each against those that begin before it ends.
    std::vector<Placed> placed;
    for (uint32_t s = 0; s < shapes.size(); ++s) {
        const Outline* outline = std::get_if<Outline>(&shapes[s]);
        if (!outline) continue;
        for (uint32_t i = 0; i < outline->pieces.size(); ++i) {
            const OutlinePiece& p = outline->pieces[i];
            Vec2 lo{std::min(p.p0.x, p.p2.x), std::min(p.p0.y, p.p2.y)}, hi{std::max(p.p0.x, p.p2.x), std::max(p.p0.y, p.p2.y)};
            if (!p.straight()) {
                lo = {std::min(lo.x, p.p1.x), std::min(lo.y, p.p1.y)};
                hi = {std::max(hi.x, p.p1.x), std::max(hi.y, p.p1.y)};
            }
            placed.push_back({s, i, lo, hi});
        }
    }
    std::sort(placed.begin(), placed.end(), [](const Placed& a, const Placed& b) { return a.lo.x < b.lo.x; });
    const auto piece_of = [&](const Placed& p) -> const OutlinePiece& { return std::get<Outline>(shapes[p.shape]).pieces[p.piece]; };
    std::map<std::pair<uint32_t, uint32_t>, std::vector<Cut>> cuts; // of the pieces that share a stretch, by shape and piece
    for (size_t i = 0; i < placed.size(); ++i)
        for (size_t j = i + 1; j < placed.size() && placed[j].lo.x <= placed[i].hi.x + furthest; ++j) {
            const Placed &a = placed[i], &b = placed[j];
            if (a.shape == b.shape) continue; // a slit in a shape is one however narrow; a cut is gone already (PathContours)
            const double near = between(a.shape, b.shape);
            if (b.lo.x > a.hi.x + near || a.lo.y > b.hi.y + near || b.lo.y > a.hi.y + near) continue;
            std::array<std::vector<Cut>, 2> found;
            if (!shared_stretch(piece_of(a), piece_of(b), near, found)) continue;
            for (const auto& [which, cut] : {std::pair{&a, &found[0]}, std::pair{&b, &found[1]}}) {
                std::vector<Cut>& all = cuts[{which->shape, which->piece}];
                all.insert(all.end(), cut->begin(), cut->end());
            }
        }
    if (cuts.empty()) return contacts;

    // Cut them, and know the parts of two pieces that are one by their ends, which are the same
    // points. Two arcs can still differ between them.
    using Ends = std::tuple<bool, float, float, float, float>; // straight or not, and the lesser end first
    std::map<Ends, std::vector<Contact>> stretches;
    for (uint32_t s = 0; s < shapes.size(); ++s) {
        Outline* outline = std::get_if<Outline>(&shapes[s]);
        if (!outline) continue;
        std::vector<OutlinePiece> pieces;
        for (uint32_t i = 0; i < outline->pieces.size(); ++i) {
            const OutlinePiece& piece = outline->pieces[i];
            const auto found = cuts.find({s, i});
            if (found == cuts.end()) {
                pieces.push_back(piece);
                continue;
            }
            std::vector<Cut>& at = found->second;
            at.push_back({0.0, piece.p0});
            at.push_back({1.0, piece.p2});
            std::sort(at.begin(), at.end(), [](const Cut& a, const Cut& b) { return a.u < b.u; });
            at.erase(std::unique(at.begin(), at.end(), [](const Cut& a, const Cut& b) { return a.at == b.at; }), at.end());
            for (size_t k = 0; k + 1 < at.size(); ++k) {
                const bool forward = std::pair(at[k].at.x, at[k].at.y) < std::pair(at[k + 1].at.x, at[k + 1].at.y);
                const Vec2 lesser = at[forward ? k : k + 1].at, greater = at[forward ? k + 1 : k].at;
                pieces.push_back(at.size() == 2 ? piece : part_of(piece, at[k].u, at[k + 1].u, at[k].at, at[k + 1].at));
                std::vector<Contact>& there = stretches[{piece.straight(), lesser.x, lesser.y, greater.x, greater.y}];
                // `reversed` for now against the lesser end; the first of each contact is put right below.
                const TouchingPiece part{s, static_cast<uint32_t>(pieces.size() - 1), !forward};
                const OutlinePiece& own = pieces.back();
                auto same = std::find_if(there.begin(), there.end(), [&](const Contact& contact) {
                    const TouchingPiece& first = contact.front();
                    const OutlinePiece& other = first.shape == s ? pieces[first.piece] : std::get<Outline>(shapes[first.shape]).pieces[first.piece];
                    return own.straight() || off_piece(other, piece_at(own, 0.5)) <= 2.0 * between(first.shape, s);
                });
                if (same == there.end()) there.push_back({part});
                else same->push_back(part);
            }
        }
        outline->pieces = std::move(pieces);
    }
    for (auto& [ends, there] : stretches)
        for (Contact& contact : there) {
            if (contact.size() < 2) continue;
            const bool first = contact.front().reversed;
            for (TouchingPiece& part : contact) part.reversed = part.reversed != first;
            contacts.push_back(std::move(contact));
        }
    return contacts;
}
