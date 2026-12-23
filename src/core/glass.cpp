#include "glass.h"

#include "scene.h"

#include <cmath>
#include <vector>

namespace {

constexpr double kBlueLessRed = 1.0 / (fraunhofer::F * fraunhofer::F) - 1.0 / (fraunhofer::C * fraunhofer::C);

double sellmeier(const double b[3], const double c[3], double nm) {
    const double um2 = nm * nm * 1e-6;
    double sum = 1.0;
    for (int i = 0; i < 3; i++) sum += b[i] * um2 / (um2 - c[i]);
    return std::sqrt(sum);
}

Glass by_formula(const char* name, const char* what, double b0, double b1, double b2, double c0, double c1, double c2) {
    Glass g{name, what, 0.0, 0.0, {b0, b1, b2}, {c0, c1, c2}};
    g.ior = sellmeier(g.b, g.c, fraunhofer::d);
    g.dispersion = sellmeier(g.b, g.c, fraunhofer::F) - sellmeier(g.b, g.c, fraunhofer::C);
    return g;
}

Glass by_numbers(const char* name, const char* what, double ior, double abbe) {
    return {name, what, ior, (ior - 1.0) / abbe, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};
}

double sq(double x) { return x * x; }

} // namespace

double Glass::index(double nm) const {
    return sellmeier() ? ::sellmeier(b, c, nm) : cauchy_of(ior, dispersion).index(nm);
}

std::span<const Glass> glasses() {
    // Sellmeier coefficients as published: Schott's data sheets for the optical glasses;
    // Malitson (1965, 1962, 1963) for fused silica, sapphire (ordinary ray) and fluorite;
    // Peter (1923) for diamond; Wood and Nassau (1982) for cubic zirconia; Shaffer (1971) for
    // moissanite (ordinary ray). Water at 20 C by its index and Abbe number from Daimon and
    // Masumura (2007); the plastics by those of their data sheets.
    static const std::vector<Glass> all = {
        by_formula("N-BK7", "crown glass: windows, lenses, most prisms",
                   1.03961212, 0.231792344, 1.01046945, 0.00600069867, 0.0200179144, 103.560653),
        by_formula("N-BAK4", "barium crown: binocular prisms",
                   1.28834642, 0.132817724, 0.945395373, 0.00779980626, 0.0315631177, 105.965875),
        by_formula("F2", "flint glass",
                   1.34533359, 0.209073176, 0.937357162, 0.00997743871, 0.0470450767, 111.886764),
        by_formula("SF10", "dense flint: dispersing prisms",
                   1.61625977, 0.259229334, 1.07762317, 0.0127534559, 0.0581983954, 116.60768),
        by_formula("N-SF11", "dense flint, more dispersive still",
                   1.73759695, 0.313747346, 1.89878101, 0.013188707, 0.0623068142, 155.23629),
        by_formula("fused silica", "pure quartz glass: fibres, low dispersion",
                   0.6961663, 0.4079426, 0.8974794, sq(0.0684043), sq(0.1162414), sq(9.896161)),
        by_formula("fluorite", "calcium fluoride: the least dispersion of all here",
                   0.5675888, 0.4710914, 3.8484723, sq(0.050263605), sq(0.1003909), sq(34.649040)),
        by_formula("sapphire", "", 1.4313493, 0.65054713, 5.3414021, sq(0.0726631), sq(0.1193242), sq(18.028251)),
        by_formula("diamond", "", 0.3306, 4.3356, 0.0, sq(0.175), sq(0.1060), 1.0),
        by_formula("cubic zirconia", "the imitation diamond: lower index, more fire",
                   1.347091, 2.117788, 9.452943, sq(0.062543), sq(0.166739), sq(24.320570)),
        by_formula("moissanite", "silicon carbide: more fire than any gem",
                   5.5515, 0.0, 0.0, sq(0.16250), 1.0, 1.0),
        by_numbers("water", "at 20 C", 1.33340, 55.76),
        by_numbers("acrylic", "PMMA, plexiglass", 1.4918, 57.4),
        by_numbers("polycarbonate", "", 1.5855, 29.9),
    };
    return all;
}

const Glass* find_glass(std::string_view name) {
    for (const Glass& glass : glasses())
        if (name == glass.name) return &glass;
    return nullptr;
}

std::string unknown_glass(std::string_view name) {
    std::string known;
    for (const Glass& glass : glasses()) known += std::string(known.empty() ? "" : ", ") + glass.name;
    return "glass '" + std::string(name) + "' is not one of " + known;
}

Cauchy cauchy_of(double ior, double dispersion) {
    const double b = dispersion / kBlueLessRed;
    return {ior - b / (fraunhofer::d * fraunhofer::d), b};
}

double index_of(const Material& m, double nm) {
    if (const Glass* glass = find_glass(m.glass); glass && glass->sellmeier()) return glass->index(nm);
    return cauchy_of(m.ior, m.dispersion).index(nm);
}
