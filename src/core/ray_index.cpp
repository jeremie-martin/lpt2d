#include "gpu_scene.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace {

// The tracer needs all forward crossings, even those beyond the first hit.
// Index whole lines. A line is y = mx + b, swapping axes on steep lines so
// |m| <= 1. Each cell in (m,b) lists candidates in original traversal order.
constexpr int kKinds = 4; // circle, segment, conic, ellipse

// A control triangle or a disk (three equal points and a radius).
struct Hull {
    Vec2 points[3];
    float radius;
};

std::vector<Hull> enclosures(const GPUScene& scene, size_t count) {
    std::vector<Hull> hulls;
    hulls.reserve(count);
    const auto point = [](const float* p) { return Vec2{p[0], p[1]}; };
    const auto disk = [&](Vec2 p, float r) { hulls.push_back({{p, p, p}, r}); };
    for (const auto& c : scene.circles)
        disk(point(c.center), c.radius);
    for (const auto& s : scene.segments)
        hulls.push_back({{point(s.a), point(s.b), point(s.b)}, 0});
    // Positive rational weights put the curve inside its control triangle.
    for (const auto& c : scene.conics)
        hulls.push_back({{point(c.p0), point(c.p1), point(c.p2)}, 0});
    for (const auto& e : scene.ellipses)
        disk(point(e.center), 1.0f / std::sqrt(std::min(e.inv_a2, e.inv_b2)));
    return hulls;
}

struct Span {
    int first, last;
    uint32_t piece;
};

std::vector<uint32_t> build_index(const GPUScene& scene, size_t count, int slopes, size_t max_words) {
    const int bins = 4 * slopes;
    const int cells = 2 * slopes * bins;

    auto hulls = enclosures(scene, count);
    Bounds bounds{hulls.front().points[0], hulls.front().points[0]};
    for (const Hull& h : hulls) {
        for (Vec2 p : h.points) {
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(h.radius))
                return {};
            bounds.min.x = std::min(bounds.min.x, p.x - h.radius);
            bounds.min.y = std::min(bounds.min.y, p.y - h.radius);
            bounds.max.x = std::max(bounds.max.x, p.x + h.radius);
            bounds.max.y = std::max(bounds.max.y, p.y + h.radius);
        }
    }
    const Vec2 centre = (bounds.min + bounds.max) * 0.5f;
    float extent = 0;
    for (Hull& h : hulls) {
        for (Vec2& p : h.points) {
            p = p - centre;
            extent = std::max(extent, std::abs(p.x) + std::abs(p.y) + std::sqrt(2.0f) * h.radius);
        }
    }
    // Leave room for float error in projection, bin selection and the
    // intersection tests. Use the original traversal if a bin is too narrow.
    const float pad = (std::abs(centre.x) + std::abs(centre.y) + extent) * 1e-4f;
    if (!(extent > 1e-15f && extent < 1e15f && pad < extent / bins))
        return {};
    const float scale = (0.5f * bins) / extent;
    const auto bin = [=](float b) { return std::clamp(int(b * scale + bins * 0.5f), 0, bins - 1); };

    // IndexBuf in trace.comp. After the header, one offset per cell and
    // kind, a sentinel, then the lists. Offsets are relative to the directory.
    std::vector<uint32_t> data{uint32_t(slopes),
                               uint32_t(bins),
                               std::bit_cast<uint32_t>(centre.x),
                               std::bit_cast<uint32_t>(centre.y),
                               std::bit_cast<uint32_t>(scale),
                               std::bit_cast<uint32_t>(8 * extent)};
    const size_t header = data.size();
    const int directory = kKinds * (cells + 1) + 1;
    data.reserve(std::min(max_words, size_t(directory) * 5 + count * slopes * 8));
    data.resize(header + directory);
    std::vector<Span> spans;
    spans.reserve(count);
    const size_t sizes[] = {scene.circles.size(), scene.segments.size(), scene.conics.size(), scene.ellipses.size()};
    for (int row = 0; row < 2 * slopes; ++row) {
        if (row == slopes)
            for (Hull& h : hulls)
                for (Vec2& p : h.points)
                    std::swap(p.x, p.y);

        // At fixed m the extrema of y - mx occur at vertices. Over the
        // slope interval each vertex moves by at most |x| times its half-width.
        const float m = (2 * (row % slopes) + 1.0f) / slopes - 1;
        const float disk_scale = std::hypot(1.0f, std::abs(m) + 1.0f / slopes);
        const auto low = [=](Vec2 p) { return p.y - m * p.x - std::abs(p.x) / slopes; };
        const auto high = [=](Vec2 p) { return p.y - m * p.x + std::abs(p.x) / slopes; };
        const int start = row * bins * kKinds;
        spans.clear();
        size_t next = 0;
        for (int kind = 0; kind < kKinds; ++kind) {
            for (uint32_t i = 0; i < sizes[kind]; ++i) {
                const Hull& h = hulls[next++];
                const auto& [a, b, c] = h.points;
                const float margin = h.radius * disk_scale + pad;
                const int lo = bin(std::min({low(a), low(b), low(c)}) - margin);
                const int hi = bin(std::max({high(a), high(b), high(c)}) + margin);
                const int first = start + kind + lo * kKinds, last = start + kind + hi * kKinds;
                spans.push_back({first, last, i});
                // Record just the changes in the number of pieces covering each
                // bin. Unsigned subtraction and the scan below cancel modulo 2^32.
                ++data[header + first];
                if (hi + 1 < bins)
                    --data[header + last + kKinds];
            }
        }
        // Scan the four kinds independently for list lengths and accumulate
        // those lengths into end offsets. Filling backwards leaves start offsets.
        uint32_t active[kKinds] = {};
        auto total = static_cast<uint32_t>(data.size() - header);
        for (int j = start; j < start + bins * kKinds; ++j) {
            auto& length = active[j % kKinds];
            length += data[header + j];
            total += length;
            data[header + j] = total;
        }
        if (header + total + count > max_words)
            return {};
        data.resize(header + total);
        for (auto it = spans.rbegin(); it != spans.rend(); ++it)
            for (int j = it->first; j <= it->last; j += kKinds)
                data[header + --data[header + j]] = it->piece;
    }

    // One exhaustive cell for origins too far away to compute b reliably.
    size_t cursor = header + cells * kKinds;
    for (const size_t n : sizes) {
        data[cursor++] = static_cast<uint32_t>(data.size() - header);
        for (uint32_t i = 0; i < n; ++i)
            data.push_back(i);
    }
    data[cursor] = static_cast<uint32_t>(data.size() - header);
    return data;
}

} // namespace

std::vector<uint32_t> GPUScene::ray_index(RayGrid grid) const {
    const size_t count = circles.size() + segments.size() + conics.size() + ellipses.size();
    if (count < 32 || count > 8192)
        return {};
    const int slopes = count >= 512 ? 64 : 32;
    constexpr size_t words = 8 * 1024 * 1024 / sizeof(uint32_t);
    // If finer bins exceed the memory or precision budget, try the standard
    // grid before falling back to direct traversal.
    if (grid == RayGrid::Fine) {
        auto index = build_index(*this, count, 2 * slopes, 3 * words);
        if (!index.empty()) return index;
    }
    return build_index(*this, count, slopes, words);
}
