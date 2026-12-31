#include "gpu_scene.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <span>

namespace {

// The tracer needs all forward crossings, even those beyond the first hit.
// Index whole lines. A line is y = mx + b, swapping axes on steep lines so
// |m| <= 1. Each cell in (m,b) lists candidates in original traversal order.
constexpr int kKinds = 4; // circle, segment, conic, ellipse

// Control triangles and disks (three equal points and a radius), in
// traversal order. Separate arrays let us project many hulls at once.
struct Hulls {
    std::vector<Vec2> points[3];
    std::vector<float> radius;

    void add(Vec2 a, Vec2 b, Vec2 c, float r = 0) {
        points[0].push_back(a);
        points[1].push_back(b);
        points[2].push_back(c);
        radius.push_back(r);
    }
};

Hulls enclosures(const GPUScene& scene, size_t count) {
    Hulls hulls;
    for (auto& vertex : hulls.points)
        vertex.reserve(count);
    hulls.radius.reserve(count);
    const auto point = [](const float* p) { return Vec2{p[0], p[1]}; };
    const auto disk = [&](Vec2 p, float r) { hulls.add(p, p, p, r); };
    for (const auto& c : scene.circles)
        disk(point(c.center), c.radius);
    for (const auto& s : scene.segments)
        hulls.add(point(s.a), point(s.b), point(s.b));
    // Positive rational weights put the curve inside its control triangle.
    for (const auto& c : scene.conics)
        hulls.add(point(c.p0), point(c.p1), point(c.p2));
    for (const auto& e : scene.ellipses)
        disk(point(e.center), 1.0f / std::sqrt(std::min(e.inv_a2, e.inv_b2)));
    return hulls;
}

struct Span {
    int first, last;
};

std::vector<uint32_t> build_index(const GPUScene& scene, size_t count, int slopes, size_t max_words) {
    const int bins = 4 * slopes;
    const int cells = 2 * slopes * bins;

    auto hulls = enclosures(scene, count);
    const auto& [a, b, c] = hulls.points;
    Bounds bounds{a.front(), a.front()};
    for (const auto& vertex : hulls.points) {
        for (size_t i = 0; i < count; ++i) {
            const Vec2 p = vertex[i];
            const float r = hulls.radius[i];
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(r))
                return {};
            bounds.min.x = std::min(bounds.min.x, p.x - r);
            bounds.min.y = std::min(bounds.min.y, p.y - r);
            bounds.max.x = std::max(bounds.max.x, p.x + r);
            bounds.max.y = std::max(bounds.max.y, p.y + r);
        }
    }
    const Vec2 centre = (bounds.min + bounds.max) * 0.5f;
    float extent = 0;
    for (auto& vertex : hulls.points) {
        for (size_t i = 0; i < count; ++i) {
            Vec2& p = vertex[i];
            p = p - centre;
            extent = std::max(extent, std::abs(p.x) + std::abs(p.y) + std::sqrt(2.0f) * hulls.radius[i]);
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
    // kind, a sentinel, then the lists. Each 32-bit offset counts 16-bit
    // primitive indices from the start of the directory. Consecutive lists
    // can share a word, including across rows.
    std::vector<uint32_t> data{uint32_t(slopes),
                               uint32_t(bins),
                               std::bit_cast<uint32_t>(centre.x),
                               std::bit_cast<uint32_t>(centre.y),
                               std::bit_cast<uint32_t>(scale),
                               std::bit_cast<uint32_t>(8 * extent)};
    const size_t header = data.size();
    const int directory = kKinds * (cells + 1) + 1;
    data.reserve(std::min(max_words, size_t(directory) * 3 + count * slopes * 4));
    data.resize(header + directory);
    uint32_t end = 2 * directory;
    const auto words_for = [=](size_t n) { return header + (n + 1) / 2; };
    const auto put = [&](uint32_t j, uint16_t piece) {
        // Write just this half, without reading the neighbouring index.
        // The shader takes the low half first, independent of byte order.
        if constexpr (std::endian::native == std::endian::big)
            j ^= 1;
        auto bytes = std::as_writable_bytes(std::span(data).subspan(header));
        std::memcpy(bytes.data() + j * sizeof(piece), &piece, sizeof(piece));
    };

    std::vector<Span> spans(count);
    const float half_width = 1.0f / slopes;
    const size_t sizes[] = {scene.circles.size(), scene.segments.size(), scene.conics.size(), scene.ellipses.size()};
    for (int row = 0; row < 2 * slopes; ++row) {
        if (row == slopes)
            for (auto& vertex : hulls.points)
                for (Vec2& p : vertex)
                    std::swap(p.x, p.y);

        // At fixed m the extrema of y - mx occur at vertices. Over the
        // slope interval each vertex moves by at most |x| times its half-width.
        const float m = (2 * (row % slopes) + 1.0f) / slopes - 1;
        const float disk_scale = std::hypot(1.0f, std::abs(m) + half_width);
        const auto low = [=](Vec2 p) { return p.y - m * p.x - std::abs(p.x) * half_width; };
        const auto high = [=](Vec2 p) { return p.y - m * p.x + std::abs(p.x) * half_width; };
        for (size_t i = 0; i < count; ++i) {
            const float margin = hulls.radius[i] * disk_scale + pad;
            spans[i].first = bin(std::min({low(a[i]), low(b[i]), low(c[i])}) - margin);
            spans[i].last = bin(std::max({high(a[i]), high(b[i]), high(c[i])}) + margin);
        }

        // Keep the scatter into the directory separate from the independent
        // projections above. Look up offsets by index across the resize.
        const size_t start = header + row * bins * kKinds;
        const auto offset = [&](int col, int kind) -> uint32_t& { return data[start + col * kKinds + kind]; };
        size_t next = 0;
        for (int kind = 0; kind < kKinds; ++kind) {
            for (size_t i = 0; i < sizes[kind]; ++i) {
                const auto [lo, hi] = spans[next++];
                // Record just the changes in the number of pieces covering each
                // bin. Unsigned subtraction and the scan below cancel modulo 2^32.
                ++offset(lo, kind);
                if (hi + 1 < bins)
                    --offset(hi + 1, kind);
            }
        }

        // Scan the four kinds independently for list lengths and accumulate
        // those lengths into end offsets. Filling backwards leaves start offsets.
        uint32_t active[kKinds] = {};
        for (int col = 0; col < bins; ++col) {
            for (int kind = 0; kind < kKinds; ++kind)
                active[kind] += offset(col, kind);
            for (int kind = 0; kind < kKinds; ++kind) {
                end += active[kind];
                offset(col, kind) = end;
            }
        }
        if (words_for(end + count) > max_words)
            return {};
        data.resize(words_for(end));
        for (int kind = kKinds - 1; kind >= 0; --kind) {
            for (size_t i = sizes[kind]; i-- > 0;) {
                const auto [lo, hi] = spans[--next];
                for (int col = lo; col <= hi; ++col)
                    put(--offset(col, kind), static_cast<uint16_t>(i));
            }
        }
    }

    // One exhaustive cell for origins too far away to compute b reliably.
    data.resize(words_for(end + count));
    size_t cursor = header + cells * kKinds;
    for (const size_t n : sizes) {
        data[cursor++] = end;
        for (uint16_t i = 0; i < n; ++i)
            put(end++, i);
    }
    data[cursor] = end;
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
