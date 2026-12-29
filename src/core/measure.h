#pragma once

// Measures of a picture: what is in it, in units anyone can check by hand. docs/FRAME_ANALYSIS.md
// has each definition and what it cannot tell; src/shaders/measure.comp does the work, and
// tests/_measures.py is the same formulas in NumPy.
//
// What has no answer in the picture or the region, such as the width of edges where there is
// none, is NaN.
//
// A picture is what a display shows: sRGB codes, 8 bits a channel or floats of 0 to 1. Lightness
// is CIE L*, 0 to 100. Colour is Oklab: chroma and differences are distances in it, where black
// and white are 1 apart. Lengths are shares of the picture's height.

#include <GL/glew.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct Tone {
    double mean = 0.0, deviation = 0.0;                     // L*
    double p1 = 0.0, p5 = 0.0, p50 = 0.0, p95 = 0.0, p99 = 0.0; // L*, of the pixel at that rank, to 0.01
    double clipped = 0.0;                                   // share of pixels with a channel at its maximum
    double dark = 0.0;                                      // share of pixels under L* 5
    std::array<uint32_t, 100> histogram{};                  // pixels in each unit of L*
};

struct Colors {
    double chroma = 0.0, chroma_p95 = 0.0; // mean, and percentile to 0.0005
    std::array<double, 36> hues{}; // share of all the chroma in each 10 degrees of Oklab hue; all 0 in a grey picture
    double colorfulness = 0.0;     // Hasler and Suesstrunk (2003): about 0 to 150 on 8-bit codes
};

struct Detail { // one value per band, from the widest
    std::vector<double> size;      // from one crest to the next, in heights: 1, 1/2, 1/4 ...
    std::vector<double> lightness; // RMS contrast, L*
    std::vector<double> color;     // RMS contrast of Oklab a and b
};

struct Edges {
    double p10 = 0.0, p50 = 0.0, p90 = 0.0; // 10 to 90 % width, in heights, by length of edge
    double share = 0.0;                     // of the frame's cells, a 32nd of its height, that hold an edge
};

struct Hold {
    double adrift = 0.0; // share lit and far from an edge
    double crisp = 0.0;  // share at an edge
};

struct Separation {
    double p10 = 0.0, p50 = 0.0, p90 = 0.0; // Oklab difference between the two sides, along its outline
};

struct Difference {
    double rms = 0.0, p95 = 0.0, p99 = 0.0; // Oklab difference, pixel by pixel
};

// A map: floats, top row first.
struct MeasureMap {
    int width = 0, height = 0;
    std::vector<float> values;
};

struct Measures { // what was asked for
    int height = 0; // of the picture, in pixels: lengths are shares of it
    std::optional<Tone> tone;
    std::optional<Colors> color;
    std::optional<Detail> detail;
    std::optional<Edges> edges;
    std::optional<Hold> hold;
    std::optional<Separation> separation;
    std::optional<Difference> against;
    std::optional<std::vector<MeasureMap>> detail_maps; // the lightness each band holds, on a grid of its own
    std::optional<MeasureMap> edge_map;  // the width of the edge at a pixel, 0 where there is none
    std::optional<MeasureMap> hold_map;  // lit times distance to the nearest edge, on the grid of 180 rows
    std::optional<MeasureMap> step_map;  // Oklab difference across each place on that grid
    std::optional<MeasureMap> difference_map; // Oklab distance to the other picture, pixel by pixel
    std::optional<MeasureMap> grey_map;  // 1 where the picture is neither dark, light nor coloured
};

// A picture in memory: three values a pixel, top row first, in one of the two.
struct Picture {
    int width = 0, height = 0;
    const uint8_t* bytes = nullptr;
    const float* floats = nullptr;
};

struct MeasureRequest {
    bool tone = false, color = false, detail = false, edges = false, hold = false, separation = false;
    bool detail_maps = false, edge_map = false, grey_map = false;
    bool hold_map = false, step_map = false, difference_map = false;
    const uint8_t* region = nullptr; // a value a pixel, top row first: only where it is not 0
    std::optional<Picture> against = {}; // a picture of the same size

    // Ask for a measure or a map by name. False if there is none of that name.
    bool add(const std::string& name);
    bool add_map(const std::string& name);
};

// Measures pictures on the GPU, in the current context. What it needs there is made when a
// request first needs it. Throws std::invalid_argument for a request that makes no sense and for a
// picture larger than the GPU takes, and std::runtime_error if the GPU fails.
class Measurer {
public:
    Measurer();
    ~Measurer(); // in the context it was used in
    Measurer(const Measurer&) = delete;
    Measurer& operator=(const Measurer&) = delete;

    // A texture as OpenGL draws it: 8 bits a channel, bottom row first.
    Measures measure(GLuint texture, int width, int height, const MeasureRequest& request);
    Measures measure(const Picture& picture, const MeasureRequest& request);

private:
    struct Gpu;
    std::unique_ptr<Gpu> gpu_;
};
