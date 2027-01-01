#include "gpu_scene.h"

#include "color.h"
#include "contacts.h"
#include "geometry.h"
#include "glass.h"
#include "lamp.h"
#include "neon.h"
#include "outline.h"
#include "spectrum.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

namespace {

constexpr size_t kRunPieces = 8;
constexpr size_t kLongOutline = 32; // pieces; below, a circle costs more than it saves
constexpr size_t kMostPieces = 255; // what GPURun::pieces can count
constexpr float kEndless = 1e30f;

constexpr uint32_t kLastLayer = 1, kInsideOnNormalSide = 2, kInsideOnOtherSide = 4;

// A primitive's `material` word: the material's index, whether crossing the
// primitive changes the medium a ray is in, and the region it bounds.
constexpr uint32_t kMaterialMask = 0x7fffu, kBoundsMedium = 0x8000u;
constexpr uint32_t kMaxRegions = 1024; // trace.comp keeps one bit for each; from here on, a contact by its first layer

// How trace.comp numbers primitives: the kind in the top four bits, the index below.
enum PrimitiveKind : uint32_t { kCircle = 0, kSegment = 1, kConic = 2, kEllipse = 3 };

// An authored material as the tracer has it: one surface model whose numbers
// say which of reflection, refraction, scattering and absorption happen
// (GPUMaterial in trace.comp).
GPUMaterial gpu_material(const Material& m) {
    const SpectralCoeffs c = rgb_to_spectral(m.color);
    const bool coloured = c.c1 != 0.0f || c.c2 != 0.0f;
    GPUMaterial g{};
    g.cauchy_a = 1.0f;
    g.spectral_c0 = c.c0;
    g.spectral_c1 = c.c1;
    g.spectral_c2 = c.c2;
    switch (m.kind) {
        case MaterialKind::Glass: {
            const Cauchy index = cauchy_of(m.ior, m.dispersion);
            g.cauchy_a = static_cast<float>(index.a);
            g.cauchy_b = static_cast<float>(index.b);
            if (const Glass* glass = find_glass(m.glass); glass && glass->sellmeier())
                for (int i = 0; i < 3; i++) {
                    g.sellmeier_b[i] = static_cast<float>(glass->b[i]);
                    g.sellmeier_c[i] = static_cast<float>(glass->c[i]);
                }
            g.absorption = m.absorption;
            g.roughness = m.roughness;
            g.transmission = 1.0f;
            g.albedo = 1.0f;
            g.spectral = m.dispersion != 0.0f || (coloured && m.absorption > 0.0f) ? 1.0f : 0.0f;
            break;
        }
        case MaterialKind::Mirror:
        case MaterialKind::Splitter:
            g.metallic = 1.0f;
            g.transmission = m.kind == MaterialKind::Splitter ? 1.0f : 0.0f;
            g.albedo = m.reflectance;
            g.roughness = m.roughness;
            g.spectral = coloured ? 1.0f : 0.0f;
            break;
        case MaterialKind::Diffuse:
            g.albedo = m.reflectance;
            g.spectral = coloured ? 1.0f : 0.0f;
            break;
        case MaterialKind::Absorber:
            break;
    }
    return g;
}

// Compare exactly what goes to GL, including signed zeros. These std430
// records have explicit padding and their sizes are checked in gpu_scene.h.
template<class T>
bool same(const std::vector<T>& a, const std::vector<T>& b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
}

} // namespace

bool GPUPrimitives::same_primitives(const GPUPrimitives& other) const {
    return same(circles, other.circles) && same(segments, other.segments) &&
           same(conics, other.conics) && same(ellipses, other.ellipses);
}

bool GPULighting::same_distribution(const GPULighting& other) const {
    return same(lights, other.lights) && same(shares, other.shares) &&
           same(spectral_lines, other.spectral_lines);
}

GPUScene::GPUScene(const Scene& scene) {
    // One GPU material per authored material in use; primitives refer to it
    // by index.
    std::map<std::string, uint32_t, std::less<>> material_index;
    auto add_material = [&](const GPUMaterial& m) {
        if (materials.size() > kMaterialMask)
            throw std::runtime_error("Renderer: a scene can hold at most 32768 materials");
        materials.push_back(m);
        return static_cast<uint32_t>(materials.size() - 1);
    };
    auto material_of = [&](std::string_view id) -> uint32_t {
        if (auto it = material_index.find(id); it != material_index.end())
            return it->second;
        const uint32_t index = add_material(gpu_material(resolve_material_id(id, scene.materials)));
        material_index.emplace(std::string(id), index);
        return index;
    };
    // A material as the surface of a body of another. Of a glass that is its roughness: what
    // depends on its index or its colour is the media's.
    std::map<std::string, uint32_t, std::less<>> surface_index;
    auto surface_of = [&](std::string_view id) -> uint32_t {
        const Material& m = resolve_material_id(id, scene.materials);
        if (m.kind != MaterialKind::Glass) return material_of(id);
        const auto [it, added] = surface_index.try_emplace(std::string(id), 0u);
        if (added) it->second = add_material(gpu_material(Material{.kind = MaterialKind::Glass, .ior = 1.0f, .roughness = m.roughness}));
        return it->second;
    };
    // The surface of a piece that starts with one and ends with another.
    std::map<std::tuple<uint32_t, uint32_t, float, float, float>, uint32_t> between_index;
    auto surface_between = [&](uint32_t from, uint32_t to, float part_from, float part_to, float arm) -> uint32_t {
        if (from == to) return from;
        const auto [it, added] = between_index.try_emplace({from, to, part_from, part_to, arm}, 0u);
        if (added) {
            GPUMaterial both{};
            both.between = from | to << 16;
            both.spectral_c0 = part_from;
            both.spectral_c1 = part_to;
            both.spectral_c2 = arm;
            it->second = add_material(both);
        }
        return it->second;
    };

    // What of the scene a ray can meet, with the material of its body. Glass on an open shape
    // bounds nothing: a session refuses it (scene_fault), and where it is drawn all the same,
    // while it is being edited, it is not there for a ray.
    struct Body {
        const Shape* shape;
        const Material* material;
        uint32_t material_index;
        bool closed;
        bool glows; // it or a surface of it: whether to look for what shines
        uint32_t bound = 0; // the part of its primitives' words that says which region they bound
        float area = std::numeric_limits<float>::infinity(); // of what it encloses
    };
    std::vector<Body> bodies;
    std::vector<Traced> traced; // each where its group puts it
    const auto add_body = [&](const Shape& shape, const Transform2D& placed) {
        const std::string& id = shape_material_id(shape);
        const Material& material = resolve_material_id(id, scene.materials);
        const bool closed = shape_is_closed(shape);
        if (material.kind == MaterialKind::Glass && !closed) return;
        bodies.push_back({&shape, &material, material_of(id), closed, uses_emissive_material(shape, scene.materials)});
        traced.push_back(trace_shape(shape, placed));
        // Before contacts cut and join it: what touches a body does not change its size.
        if (closed) bodies.back().area = static_cast<float>(traced_area(traced.back()));
    };
    for (const Shape& shape : scene.shapes) add_body(shape, {});
    for (const Group& group : scene.groups)
        for (const Shape& shape : group.shapes) add_body(shape, group.transform);
    const std::vector<Contact> contacts = find_contacts(traced);

    // The regions that glass fills. A ray holds those it is inside as bits and is in the lowest
    // one set (trace.comp), so they are numbered from the innermost out: the smaller inside the
    // larger. Break ties by index, then by the actual optical coefficients (including Sellmeier).
    const auto medium_rank = [&](const Body& body) {
        return std::tie(body.material->ior, materials[body.material_index]);
    };
    {
        std::vector<uint32_t> order;
        for (uint32_t i = 0; i < bodies.size(); ++i) {
            if (bodies[i].closed && bodies[i].material->kind == MaterialKind::Glass) order.push_back(i);
        }
        if (order.size() > kMaxRegions)
            throw std::runtime_error("Renderer: a scene can hold at most 1024 separate bodies of glass");
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            return bodies[a].area != bodies[b].area ? bodies[a].area < bodies[b].area : medium_rank(bodies[a]) > medium_rank(bodies[b]);
        });
        for (const uint32_t i : order) {
            bodies[i].bound = kBoundsMedium | static_cast<uint32_t>(regions.size()) << 16;
            regions.push_back({bodies[i].material_index | bodies[i].bound, 0u});
        }
    }
    num_regions = (int)regions.size();

    // The tracer that knows of them is for a scene that has a contact, or a body with a surface
    // that is not its own.
    surfaces = !contacts.empty();

    // The surface a body has where a piece of its outline names `edge`: that, its own, or its material.
    static const std::string unnamed;
    const auto surface_id = [&](const Body& body, const std::string& edge) -> const std::string& {
        return effective_surface_id(*body.shape, *body.material, edge);
    };
    const auto surface_index_of = [&](const Body& body, const std::string& id) {
        if (id == shape_material_id(*body.shape)) return body.material_index;
        surfaces = true;
        return surface_of(id);
    };

    // A piece of a body as part of a primitive that runs the same way or the other: the surface it
    // gives it, and what of that shines from it. `piece` is null for a circle or an ellipse.
    const auto surface_word = [&](const Body& body, const OutlinePiece* piece, bool reversed) -> uint32_t {
        const uint32_t from = surface_index_of(body, surface_id(body, piece ? piece->surface_from : unnamed));
        if (!piece || piece->surface_from == piece->surface_to) return from | body.bound;
        const uint32_t to = surface_index_of(body, surface_id(body, piece->surface_to));
        return body.bound | (reversed ? surface_between(to, from, 1.0f - piece->part_to, 1.0f - piece->part_from, 1.0f - piece->arm)
                                      : surface_between(from, to, piece->part_from, piece->part_to, piece->arm));
    };
    const auto shines = [&](uint32_t prim, const Body& body, const OutlinePiece* piece, bool reversed, uint32_t word, float length, int32_t layer) {
        if (!(length > 0.0f)) return;
        // Outlines have their inside on the left, which is the side of a piece's normal; those of circles and ellipses point out.
        const int32_t interior = !body.closed ? 0 : piece && !reversed ? 1 : -1;
        const auto shine = [&](const std::string& id, float at_start, float at_end) {
            const Material& m = resolve_material_id(id, scene.materials);
            if (m.emission > 0.0f)
                emitters.push_back({prim, length, m.emission * length, interior, id, word & kMaterialMask, layer, at_start, at_end});
        };
        const std::string& from = surface_id(body, piece ? piece->surface_from : unnamed);
        const std::string& to = surface_id(body, piece ? piece->surface_to : unnamed);
        if (from == to) return shine(from, 1.0f, 1.0f);
        shine(reversed ? to : from, 1.0f, 0.0f);
        shine(reversed ? from : to, 0.0f, 1.0f);
    };

    // Where the pieces of each outline start among all of a kind, for cutting them into runs.
    std::vector<size_t> outline_segs, outline_conics;

    // The contact a piece is part of. The first shape's piece is traced for all of them.
    std::map<std::pair<uint32_t, uint32_t>, const Contact*> contact_of;
    for (const Contact& contact : contacts)
        for (const TouchingPiece& part : contact) contact_of[{part.shape, part.piece}] = &contact;

    // Trace a piece, or a circle or an ellipse: `add` is given its word and returns its number.
    const auto trace_piece = [&](uint32_t shape, uint32_t piece, const OutlinePiece* own, float around, auto&& add) {
        const Body& body = bodies[shape];
        const auto length = [&] { return own ? own->length() : around; };
        const auto found = contact_of.empty() ? contact_of.end() : contact_of.find({shape, piece});
        if (found == contact_of.end()) {
            const uint32_t word = surface_word(body, own, false), prim = add(word);
            if (body.glows) shines(prim, body, own, false, word, length(), -1);
            return;
        }
        const Contact& contact = *found->second;
        if (contact.front().shape != shape || contact.front().piece != piece) return;
        // Its layers, from the smallest body out and open shapes last: that is the order in which
        // they are looked at, and it must not be that of the scene.
        struct Layer {
            const Body* body;
            const OutlinePiece* piece;
            bool reversed;
            uint32_t word;
        };
        std::vector<Layer> layers;
        for (const TouchingPiece& part : contact) {
            const Outline* outline = std::get_if<Outline>(&traced[part.shape]);
            const OutlinePiece* its = outline ? &outline->pieces[part.piece] : nullptr;
            layers.push_back({&bodies[part.shape], its, part.reversed, surface_word(bodies[part.shape], its, part.reversed)});
        }
        // shown_surface keeps the first of otherwise equal layers. Prefer the brighter
        // coating. Compare both ends in the layer's own direction, independent of which
        // primitive represents the contact, including the part of a blended corner.
        const auto rank = [&](const Layer& l) {
            const auto coat = [&](const std::string& edge) {
                const Material m = used_fields(resolve_material_id(surface_id(*l.body, edge), scene.materials));
                return std::tuple(m.emission, m.kind, m.reflectance, m.roughness, m.color,
                                  m.emission > 0.0f ? m.emission_spectrum : LightSpectrum{});
            };
            const auto* p = l.piece;
            return std::tuple(coat(p ? p->surface_from : unnamed), coat(p ? p->surface_to : unnamed),
                              p ? p->part_from : 0.0f, p ? p->part_to : 1.0f, p ? p->arm : 0.5f,
                              p && std::tie(p->p0.x, p->p0.y) < std::tie(p->p2.x, p->p2.y), medium_rank(*l.body));
        };
        std::sort(layers.begin(), layers.end(), [&](const Layer& a, const Layer& b) {
            return a.body->area != b.body->area ? a.body->area < b.body->area : rank(a) > rank(b);
        });
        const size_t first = regions.size() - num_regions;
        if (kMaxRegions + first + layers.size() > 0xffffu)
            throw std::runtime_error("Renderer: too many bodies of the scene touch one another");
        const uint32_t prim = add(kBoundsMedium | static_cast<uint32_t>(kMaxRegions + first) << 16);
        for (const Layer& l : layers) {
            const bool inside_left = l.piece && !l.reversed;
            regions.push_back({l.word, (&l == &layers.back() ? kLastLayer : 0u) |
                                           (!l.body->closed ? 0u : inside_left ? kInsideOnNormalSide : kInsideOnOtherSide)});
            if (l.body->glows) shines(prim, *l.body, l.piece, l.reversed, l.word, length(), static_cast<int32_t>(&l - layers.data()));
        }
    };
    for (uint32_t s = 0; s < bodies.size(); ++s) {
        std::visit(overloaded{
            [&](const Circle& c) {
                if (!(c.radius > 0.0f))
                    return;
                trace_piece(s, 0, nullptr, TWO_PI * c.radius, [&](uint32_t word) {
                    circles.push_back({{c.center.x, c.center.y}, c.radius, word});
                    return kCircle << 28 | (uint32_t)(circles.size() - 1);
                });
            },
            [&](const Ellipse& e) {
                if (!(e.semi_a > 0.0f) || !(e.semi_b > 0.0f))
                    return;
                const float cr = std::cos(e.rotation), sr = std::sin(e.rotation);
                trace_piece(s, 0, nullptr, shape_perimeter(e), [&](uint32_t word) {
                    ellipses.push_back({{e.center.x, e.center.y}, 1.0f / (e.semi_a * e.semi_a),
                                        1.0f / (e.semi_b * e.semi_b), cr, sr, word, 0.0f});
                    return kEllipse << 28 | (uint32_t)(ellipses.size() - 1);
                });
            },
            [&](const Outline& outline) {
                outline_segs.push_back(segments.size());
                outline_conics.push_back(conics.size());
                for (uint32_t i = 0; i < outline.pieces.size(); ++i) {
                    const OutlinePiece& p = outline.pieces[i];
                    trace_piece(s, i, &p, 0.0f, [&](uint32_t word) {
                        if (p.straight()) {
                            segments.push_back({{p.p0.x, p.p0.y}, {p.p2.x, p.p2.y}, word, 0.0f});
                            return kSegment << 28 | (uint32_t)(segments.size() - 1);
                        }
                        conics.push_back({{p.p0.x, p.p0.y}, {p.p1.x, p.p1.y}, {p.p2.x, p.p2.y}, p.w, word});
                        return kConic << 28 | (uint32_t)(conics.size() - 1);
                    });
                }
            },
        }, traced[s]);
    }

    // The runs of pieces a ray is tried against before the pieces themselves. A conic arc lies
    // within the triangle of its three points, its weight being positive.
    const auto cut_runs = [&](std::vector<size_t> starts, size_t count, auto&& points_of) {
        const auto add = [&](Vec2 centre, float radius, size_t first, size_t end) {
            runs.push_back({{centre.x, centre.y}, radius, (uint32_t)(first << 8 | (end - first))});
        };
        size_t tried = 0; // the first piece in no run yet
        const auto add_short = [&](size_t end) {
            for (; tried < end; tried = std::min(tried + kMostPieces, end))
                add({}, kEndless, tried, std::min(tried + kMostPieces, end));
        };
        starts.push_back(count);
        for (size_t o = 0; o + 1 < starts.size(); ++o) {
            if (starts[o + 1] - starts[o] < kLongOutline) continue;
            add_short(starts[o]);
            for (; tried < starts[o + 1]; tried = std::min(tried + kRunPieces, starts[o + 1])) {
                const size_t end = std::min(tried + kRunPieces, starts[o + 1]);
                std::vector<Vec2> points;
                for (size_t i = tried; i < end; ++i) points_of(i, points);
                Vec2 lo = points[0], hi = points[0];
                for (const Vec2 p : points) {
                    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)};
                    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)};
                }
                const Vec2 centre = (lo + hi) * 0.5f;
                float radius = 0.0f;
                for (const Vec2 p : points) radius = std::max(radius, (p - centre).length());
                add(centre, radius, tried, end);
            }
        }
        add_short(count);
    };
    cut_runs(outline_segs, segments.size(), [&](size_t i, std::vector<Vec2>& points) {
        points.insert(points.end(), {{segments[i].a[0], segments[i].a[1]}, {segments[i].b[0], segments[i].b[1]}});
    });
    num_segment_runs = (int)runs.size();
    cut_runs(outline_conics, conics.size(), [&](size_t i, std::vector<Vec2>& points) {
        const GPUConic& k = conics[i];
        points.insert(points.end(), {{k.p0[0], k.p0[1]}, {k.p1[0], k.p1[1]}, {k.p2[0], k.p2[1]}});
    });

    // Match ior_at on the actual media. A coloured absorber can need
    // four wavelengths even when they all travel in the same direction.
    for (const GPUMaterial& m : materials) {
        if (m.cauchy_b != 0.0f || m.sellmeier_b[0] != 0.0f) dispersive = true;
        if (m.absorption > 0.0f && (m.spectral_c1 != 0.0f || m.spectral_c2 != 0.0f))
            records_per_piece = 4;
    }
}

namespace {

// Divide the full integer coordinate among positive masses. Reserve one
// tick for each mass too small to guarantee one even if every other
// source needed a tick. Round the remaining CDF on the remaining grid.
// This spreads the cost across all sources instead of charging the next
// or last one, which can itself be faint.
double distribute(std::span<const double> masses, auto emit) {
    if (masses.empty()) return 0;
    constexpr uint64_t grid = 1ull << 32;
    const double total = std::accumulate(masses.begin(), masses.end(), 0.0);
    if (!(total > 0) || !std::isfinite(total) || masses.size() > grid / 2)
        throw std::invalid_argument("Invalid light distribution");
    const double threshold = total / (grid - masses.size());
    uint64_t available = grid;
    double regular = 0;
    for (const double mass : masses) {
        if (mass < threshold) --available;
        else regular += mass;
    }

    uint64_t reserved = 0, first = 0;
    double cumulative = 0;
    for (const double mass : masses) {
        if (mass < threshold) ++reserved;
        else cumulative += mass;
        const uint64_t end = reserved + std::llround((cumulative / regular) * available);
        const double weight = (mass / total) * grid / (end - first);
        if (end <= first || !(weight >= std::numeric_limits<float>::min()))
            throw std::invalid_argument("Relative light or spectral line power is below the GPU range");
        emit(GPUShare{uint32_t(end - 1), float(weight)});
        first = end;
    }
    return total;
}

// Pack lamp, sky and surface emission with the same spectrum and power
// conventions, whether tracing the whole scene or a single source.
struct LightWriter {
    GPULighting& gpu;
    std::vector<double> powers;
    double width_sum = 0.0, sweep = 0.0;

    // The numbers of a light that are its spectrum's.
    void set_spectrum(GPULight& gl, const LightSpectrum& spectrum) {
        gl.wavelength_min = spectrum.type == LightSpectrumType::Range ? spectrum.wavelength_min : 380.0f;
        gl.wavelength_max = spectrum.type == LightSpectrumType::Range ? spectrum.wavelength_max : 780.0f;
        gl.spectrum_type = static_cast<uint32_t>(spectrum.type);
        const LightColour colour = light_colour(spectrum);
        gl.level = colour.level;
        gl.whole[0] = colour.whole.r; gl.whole[1] = colour.whole.g; gl.whole[2] = colour.whole.b;
        if (spectrum.type == LightSpectrumType::Color) {
            gl.spectral_c0 = colour.coeffs.c0;
            gl.spectral_c1 = colour.coeffs.c1;
            gl.spectral_c2 = colour.coeffs.c2;
        } else if (spectrum.type == LightSpectrumType::Blackbody) {
            gl.spectral_c0 = spectrum.temperature;
        } else if (spectrum.type == LightSpectrumType::Lines) {
            gl.lines_first = (uint32_t)gpu.spectral_lines.size();
            std::vector<double> weights;
            weights.reserve(spectrum.lines.size());
            for (const auto& line : spectrum.lines) {
                if (!(line.weight > 0)) continue;
                weights.push_back(line.weight);
                gpu.spectral_lines.push_back({line.wavelength, float(line_sigma(line)), {}});
            }
            gl.lines_count = uint32_t(weights.size());
            size_t i = gl.lines_first;
            distribute(weights, [&](GPUShare s) { gpu.spectral_lines[i++].share = s; });
        }
    }

    // Every light has its share of the rays. One that is off has none and is left out: the tracer
    // chooses among lights that shine.
    void add_light(const GPULight& gl, double intensity, double width, double angle = TWO_PI) {
        if (!(intensity > 0)) return;
        powers.push_back(intensity);
        gpu.lights.push_back(gl);
        width_sum += intensity * width;
        sweep += angle;
    }

    void lamp(const Light& source, const Transform2D& placed, float intensity) {
        if (!(intensity > 0.0f)) return;
        GPULight gl{};
        gl.from = -1;
        std::visit([&](const auto& l) { set_spectrum(gl, l.spectrum); }, source);
        // A neon keeps its original vertices. Stretch the conics they
        // describe, as for a grouped Path.
        const bool neon = std::holds_alternative<NeonLight>(source);
        const Light light = neon ? source : transform_light(source, placed);
        std::visit(overloaded{
            [&](const PointLight& l) {
                gl.type = 0;
                gl.pos_a[0] = l.position.x; gl.pos_a[1] = l.position.y;
                add_light(gl, intensity, 0);
            },
            [&](const SegmentLight& l) {
                gl.type = 1;
                gl.pos_a[0] = l.a.x; gl.pos_a[1] = l.a.y;
                gl.pos_b[0] = l.b.x; gl.pos_b[1] = l.b.y;
                add_light(gl, intensity, (l.b - l.a).length());
            },
            [&](const NeonLight& l) {
                const Traced line = trace_shape(l.path(), placed);
                for (const NeonPiece& p : neon_emitters(std::get<Outline>(line))) {
                    gl.type = p.w == 0 ? 1 : 5;
                    gl.pos_a[0] = p.a.x; gl.pos_a[1] = p.a.y;
                    gl.pos_b[0] = p.b.x; gl.pos_b[1] = p.b.y;
                    gl.dir[0] = p.control.x; gl.dir[1] = p.control.y;
                    gl.source_radius = p.w;
                    gl.spread = p.first;
                    gl.softness = p.last;
                    add_light(gl, double(intensity) * p.length, p.length);
                }
            },
            [&](const ProjectorLight& l) {
                gl.type = 2;
                gl.softness = l.softness;
                gl.pos_a[0] = l.position.x; gl.pos_a[1] = l.position.y;
                gl.around = l.source == ProjectorSource::Ball ? 1u : 0u;
                Vec2 d = l.direction.normalized();
                gl.dir[0] = d.x; gl.dir[1] = d.y;
                gl.spread = l.spread * 0.5f; // store half-angle
                gl.source_radius = l.source_radius;
                add_light(gl, intensity, 2.0 * l.source_radius, l.spread);
            },
        }, light);
    }

    void finish() {
        gpu.shares.reserve(powers.size());
        gpu.total_power = distribute(powers, [&](GPUShare s) { gpu.shares.push_back(s); });
        // A ray's starting position spans the width of its source.
        // The heading coordinate runs through every source in turn.
        // Use at least one view width for that sweep, even for narrow beams.
        if (gpu.total_power > 0)
            gpu.width_per_radian = (width_sum / gpu.total_power) / std::max(sweep, 1.0);
    }
};

} // namespace

GPULighting::GPULighting(const Light& lamp, const Transform2D& placed) {
    LightWriter writer{*this, {}};
    writer.lamp(lamp, placed, 1.0f);
    writer.finish();
}

GPULighting::GPULighting(const Scene& scene, const Bounds& bounds, Canvas canvas,
                         const std::vector<SurfaceEmitter>& emitters, std::span<const size_t> separate) {
    LightWriter writer{*this, {}};
    for_each_placed_light(scene, [&](size_t i, const Light& lamp, const Transform2D& placed) {
        if (!std::binary_search(separate.begin(), separate.end(), i))
            writer.lamp(lamp, placed, std::visit([](const auto& l) { return l.intensity; }, lamp));
    });
    if (scene.sky.intensity > 0.0f) {
        // The sky comes in through a circle around everything, evenly along it and by Lambert's
        // law, which is what light the same from every side does. The circle holds the shapes,
        // since any of them changes the light that reaches a point, and what the frame shows.
        // The light inside is the power that comes in over twice the radius.
        // The image shows more than `bounds` where its shape is not theirs.
        const ViewportXform view = viewport_xform(bounds, canvas.width, canvas.height);
        const Vec2 shown_min = bounds.min - Vec2{view.offset_x, view.offset_y} / view.scale;
        Bounds all{shown_min, shown_min + Vec2{(float)canvas.width, (float)canvas.height} / view.scale};
        const Bounds held = compute_bounds(scene, 0.0f);
        all.min = {std::min(held.min.x, all.min.x), std::min(held.min.y, all.min.y)};
        all.max = {std::max(held.max.x, all.max.x), std::max(held.max.y, all.max.y)};
        const Vec2 centre = (all.min + all.max) * 0.5f;
        const float radius = (all.max - centre).length() * 1.001f;
        GPULight gl{};
        gl.type = 4;
        gl.from = -1;
        gl.pos_a[0] = centre.x; gl.pos_a[1] = centre.y;
        gl.source_radius = radius;
        writer.set_spectrum(gl, scene.sky.spectrum);
        writer.add_light(gl, double(scene.sky.intensity) * 2 * radius, 2.0 * radius);
    }
    std::map<const Material*, GPULight> glows; // a spectrum takes far longer to work out than a piece to add
    for (const SurfaceEmitter& e : emitters) {
        const Material& material = scene.materials.at(e.material_id);
        const auto [found, added] = glows.try_emplace(&material);
        if (added) writer.set_spectrum(found->second, material.emission_spectrum);
        GPULight gl = found->second;
        gl.type = 3;
        gl.from = (int32_t)e.prim;
        gl.interior = e.interior;
        gl.length = e.length;
        gl.around = e.surface;
        gl.pos_a[0] = e.at_start; gl.pos_a[1] = e.at_end;
        gl.pos_b[0] = (float)e.layer;
        writer.add_light(gl, e.intensity, e.length);
    }

    writer.finish();
}
