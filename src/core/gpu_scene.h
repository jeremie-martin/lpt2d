#pragma once

#include "scene.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

// ─── GPU data structures (must match GLSL layout under std430) ───────

struct GPUCircle {
    float center[2];
    float radius;
    uint32_t material; // and the region, in the high 16 bits
};
static_assert(sizeof(GPUCircle) == 16);

struct GPUSegment {
    float a[2];
    float b[2];
    uint32_t material; // and the region, in the high 16 bits
    float _pad;
};
static_assert(sizeof(GPUSegment) == 24);

// An arc of a conic (see outline.h).
struct GPUConic {
    float p0[2];
    float p1[2];
    float p2[2];
    float w;
    uint32_t material; // and the region, in the high 16 bits
};
static_assert(sizeof(GPUConic) == 32);

// Consecutive pieces, all straight or all curved: some of a long outline and a circle around
// them, or those of short outlines, always tried (an endless radius).
struct GPURun {
    float center[2];
    float radius;
    uint32_t pieces; // how many in the low 8 bits, the first in those above
};
static_assert(sizeof(GPURun) == 16);

struct GPUEllipse {
    float center[2];
    float inv_a2, inv_b2;
    float rot_cos, rot_sin;
    uint32_t material; // and the region, in the high 16 bits
    float _pad;
};
static_assert(sizeof(GPUEllipse) == 32);

// A region a ray can be inside (trace.comp, "Media"): a word like those of its boundary
// primitives, with the material that fills it. The regions are followed by the layers of the
// contacts ("Contacts"): each the word its shape's primitive would carry if it were traced, and
// which sides of the traced one the shape's inside is on.
struct GPURegion {
    uint32_t medium;
    uint32_t layer;
};
static_assert(sizeof(GPURegion) == 8);

struct GPUMaterial {
    float cauchy_a, roughness, metallic, transmission; // the index is cauchy_a + cauchy_b / nm^2 ...
    float absorption, cauchy_b, albedo;
    uint32_t between; // not 0: no surface but one that goes from one to another along a piece, whose indices these are (low 16 bits, high 16)
    // The coefficients of its colour (color.h). Where `between` is not 0: which part of the way
    // between the two a piece is, from and to, and OutlinePiece::arm.
    float spectral_c0, spectral_c1, spectral_c2;
    float spectral; // 1 when anything about it depends on wavelength
    float sellmeier_b[3], sellmeier_c[3]; // ... or, with b[0] not 0, a Sellmeier formula (glass.h)

    auto operator<=>(const GPUMaterial&) const = default;
};
static_assert(sizeof(GPUMaterial) == 72);

struct GPULight {
    uint32_t type;    // 0=point, 1=segment, 2=projector, 3=the surface of a primitive, 4=the sky, 5=neon arc
    uint32_t around;  // projector: rays start around a circle of its radius, not along its aperture;
                      // type 3: the surface that shines, as the primitive's word would have it
    float level;      // what its spectrum is multiplied by: 1, but for a black body what brings its mean to 1
    float softness;
    float pos_a[2];       // type 3: how much of the piece's surface it is at the piece's two ends
    float pos_b[2];       // type 3: where the primitive is a contact, the shape's layer in it, else -1
    float dir[2];         // neon arc: control point between pos_a and pos_b, weight in source_radius,
                           // and the two slopes of the inverse arc length in spread and softness
    float spread;         // projector half-angle radians, 0 for point/segment
    float source_radius;  // projector aperture radius, 0 for point/segment
    float wavelength_min; // nm, default 380
    float wavelength_max; // nm, default 780
    uint32_t spectrum_type; // LightSpectrumType; black body: c0 is the temperature
    float spectral_c0;
    float spectral_c1;
    float spectral_c2;
    float whole[3];   // colour of the light's whole spectrum
    int32_t from;          // type 3: the primitive that shines, as trace.comp numbers them; else -1
    int32_t interior;      // type 3: +1 if the shape's inside is on the primitive's normal side, -1 if on the other, 0 if it has none
    float length;          // type 3: length of the primitive
    uint32_t lines_first;  // a spectrum of lines: its first line among all the lights' and how many it has
    uint32_t lines_count;
};
static_assert(sizeof(GPULight) == 104);

// One line of a light's spectrum: a bell about `nm`, `sigma` wide. `share_end` is where its
// share of the light ends among its spectrum's lines, the last at 1.
struct GPUSpectralLine {
    float nm, sigma, share_end, unused;
};
static_assert(sizeof(GPUSpectralLine) == 16);

// These four packed arrays fully determine the line index and its primitive IDs.
struct GPUPrimitives {
    std::vector<GPUCircle> circles;
    std::vector<GPUSegment> segments;
    std::vector<GPUConic> conics;
    std::vector<GPUEllipse> ellipses;
    bool same_primitives(const GPUPrimitives& other) const;
};

// Primitives whose surface shines. One that goes from one surface to another shines as each
// of them, by the share there is of it: `at_start` and `at_end` are 1 and 0, or 0 and 1.
struct SurfaceEmitter {
    uint32_t prim;
    float length;
    float intensity;
    int32_t interior;
    std::string material_id; // the original scene can be gone by the next frame
    uint32_t surface;
    int32_t layer;
    float at_start, at_end;
};

// A finer grid shortens the lists at each bounce but costs more to build and upload.
enum class RayGrid { Standard, Fine };
constexpr RayGrid ray_grid(int64_t rays) {
    return rays >= 500'000 ? RayGrid::Fine : RayGrid::Standard;
}

// Geometry and materials for trace.comp, independent of the lamps and view.
struct GPUScene : GPUPrimitives {
    explicit GPUScene(const Scene& scene);
    // IndexBuf for trace.comp, empty when the original traversal is preferable.
    std::vector<uint32_t> ray_index(RayGrid grid = RayGrid::Standard) const;

    std::vector<GPURun> runs;
    std::vector<SurfaceEmitter> emitters;
    std::vector<GPUMaterial> materials;
    std::vector<GPURegion> regions;

    int num_segment_runs; // the rest of the runs are conics
    int num_regions;      // the rest of the region buffer holds contact layers
    int records_per_piece = 1;
    bool surfaces;
};

// Light selection depends on surface emitters, lamps and the extent of the sky.
struct GPULighting {
    // A single lamp at unit intensity, including all the pieces of a neon.
    GPULighting(const Light& lamp, const Transform2D& placed);
    // Omit lamps drawn separately, in increasing order of their position in for_each_light.
    GPULighting(const Scene& scene, const Bounds& bounds, Canvas canvas, const std::vector<SurfaceEmitter>& emitters,
                std::span<const size_t> separate = {});
    std::vector<GPULight> lights;
    // Where the share of each light ends among the 2^32 numbers one is chosen by (trace.comp), the last at the top.
    std::vector<uint32_t> share_ends;
    std::vector<GPUSpectralLine> spectral_lines;
    double total_power = 0.0;
    double width_per_radian = 0.0; // for ordering work, independent of the scale of the power
    // Power scales the accumulated image. Only the packed tables affect paths.
    bool same_distribution(const GPULighting& other) const;
};
