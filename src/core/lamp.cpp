#include "lamp.h"

#include <vector>

namespace {

Lamp hot(const char* name, const char* what, float kelvin) { return {name, what, light_spectrum_blackbody(kelvin)}; }

Lamp lines(const char* name, const char* what, std::vector<SpectralLine> of) {
    return {name, what, light_spectrum_lines(std::move(of))};
}

} // namespace

std::span<const Lamp> lamps() {
    // Wavelengths of the lines in air, from the NIST atomic spectra tables; their shares are
    // those of a typical lamp of the kind, which vary with pressure and current. The diodes
    // and the tubes are their makers' typical curves, as bells.
    static const std::vector<Lamp> all = {
        hot("candle", "a flame, 1900 K", 1900.0f),
        hot("tungsten", "a filament bulb, 2800 K", 2800.0f),
        hot("halogen", "a hotter filament, 3200 K", 3200.0f),
        hot("sun", "sunlight above the air, 5772 K", 5772.0f),
        hot("daylight", "an overcast sky, 6500 K", 6500.0f),
        lines("sodium", "a low-pressure street lamp: the yellow doublet", {{589.0f, 0.0f, 2.0f}, {589.6f, 0.0f, 1.0f}}),
        lines("mercury", "a mercury discharge: violet, blue, green and yellow lines",
              {{404.7f, 0.0f, 0.4f}, {435.8f, 0.0f, 1.0f}, {546.1f, 0.0f, 0.9f}, {577.0f, 0.0f, 0.25f}, {579.1f, 0.0f, 0.25f}}),
        lines("hydrogen", "the Balmer lines: red, cyan, blue, violet",
              {{656.3f, 0.0f, 1.0f}, {486.1f, 0.0f, 0.35f}, {434.0f, 0.0f, 0.15f}, {410.2f, 0.0f, 0.08f}}),
        lines("helium", "a helium discharge: yellow above all",
              {{447.1f, 0.0f, 0.2f}, {471.3f, 0.0f, 0.05f}, {492.2f, 0.0f, 0.1f}, {501.6f, 0.0f, 0.3f},
               {587.6f, 0.0f, 1.0f}, {667.8f, 0.0f, 0.3f}, {706.5f, 0.0f, 0.2f}}),
        lines("neon", "a neon sign: a comb of orange and red lines",
              {{585.2f, 0.0f, 0.5f}, {594.5f, 0.0f, 0.4f}, {609.6f, 0.0f, 0.5f}, {614.3f, 0.0f, 0.6f}, {626.6f, 0.0f, 0.5f},
               {633.4f, 0.0f, 0.6f}, {640.2f, 0.0f, 1.0f}, {650.6f, 0.0f, 0.6f}, {667.8f, 0.0f, 0.4f}, {703.2f, 0.0f, 0.4f}}),
        lines("white LED", "a blue diode under a yellow phosphor, about 5000 K",
              {{450.0f, 22.0f, 0.25f}, {570.0f, 125.0f, 0.75f}}),
        lines("warm LED", "the same with more phosphor, about 3000 K", {{455.0f, 22.0f, 0.1f}, {605.0f, 130.0f, 0.9f}}),
        lines("fluorescent", "a three-band tube: mercury lines and narrow phosphors",
              {{435.8f, 0.0f, 0.15f}, {490.0f, 30.0f, 0.1f}, {546.1f, 8.0f, 0.35f}, {611.0f, 10.0f, 0.4f}}),
        lines("HeNe laser", "red, 632.8 nm", {{632.8f, 0.0f, 1.0f}}),
        lines("green laser", "a frequency-doubled Nd:YAG, 532 nm", {{532.0f, 0.0f, 1.0f}}),
        lines("argon laser", "blue-green: 488 and 514.5 nm", {{488.0f, 0.0f, 0.7f}, {514.5f, 0.0f, 1.0f}}),
        lines("blue laser", "a diode, 445 nm", {{445.0f, 2.0f, 1.0f}}),
        lines("violet laser", "a diode, 405 nm", {{405.0f, 2.0f, 1.0f}}),
        lines("red laser", "a diode, 650 nm", {{650.0f, 2.0f, 1.0f}}),
    };
    return all;
}

const Lamp* find_lamp(std::string_view name) {
    for (const Lamp& lamp : lamps())
        if (name == lamp.name) return &lamp;
    return nullptr;
}

double line_share(const LightSpectrum& spectrum, size_t index) {
    double all = 0.0;
    for (const SpectralLine& line : spectrum.lines) all += line.weight;
    return all > 0.0 ? spectrum.lines[index].weight / all : 0.0;
}
