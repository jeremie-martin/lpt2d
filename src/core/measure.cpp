#include "measure.h"

#include "gl_shader_utils.h"
#include "shaders.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <stdexcept>

namespace {

// The histograms, and where each starts in the buffer of counts.
constexpr int kLightnessSteps = 20001;  // half a hundredth of L*
constexpr int kChromaLevels = 701;      // 0.0005 of Oklab; no colour of sRGB has more than 0.33
constexpr int kHues = 36;
constexpr int kDifferenceLevels = 10001; // a ten-thousandth of Oklab
constexpr int kWidthBins = 1024; // a 64th of an octave
// In pixels: from half a pixel, less than a hard edge has at any slant, to twice the largest picture there is.
constexpr double kWidthBinsPerOctave = 64.0, kWidthOctavesBelow = 1.0;
constexpr int kLightness = 0; // of the pixels that are not clipped, then of those that are
constexpr int kChroma = kLightness + 2 * kLightnessSteps; // of each hue in turn
constexpr int kDifference = kChroma + kHues * kChromaLevels;
constexpr int kSeparations = kDifference + kDifferenceLevels;
constexpr int kWidths = kSeparations + kDifferenceLevels;
constexpr int kCells = kWidths + 2 * kWidthBins;

// The same for measure.comp.
std::string layout_defines() {
    std::string out;
    const auto whole = [&](const char* name, int value, const char* suffix = "u") {
        out += "#define " + std::string(name) + " " + std::to_string(value) + suffix + "\n";
    };
    whole("LIGHTNESS", kLightness);
    whole("LIGHTNESS_STEPS", kLightnessSteps);
    whole("CHROMA", kChroma);
    whole("CHROMA_LEVELS", kChromaLevels);
    whole("HUES", kHues);
    whole("DIFFERENCE", kDifference);
    whole("DIFFERENCE_LEVELS", kDifferenceLevels);
    whole("SEPARATIONS", kSeparations);
    whole("WIDTHS", kWidths);
    whole("WIDTH_BINS", kWidthBins, "");
    whole("WIDTH_BINS_PER_OCTAVE", (int)kWidthBinsPerOctave, ".0");
    whole("WIDTH_OCTAVES_BELOW", (int)kWidthOctavesBelow, ".0");
    whole("CELLS", kCells);
    return out;
}

constexpr int kHoldRows = 180;           // across the height, at every resolution
constexpr int kFar = kHoldRows / 10;     // a tenth of the height from the nearest edge
constexpr int kCellRows = 32;            // of a frame, for the share that has an edge
constexpr double kWidestEdge = 0.03;     // of the height
constexpr double kOutlineRadius = 0.01;  // of the height: how far each side of an outline is looked at
constexpr int kTile = 16;                // the shader's work group
constexpr int kMostTaps = 24;            // of a blur, on one side

// A band is the difference of two gaussians, the wider twice the other. It answers most to a sine
// wave whose period is this many times the narrower one's standard deviation, by this much.
const double kPeriod = std::numbers::pi * std::sqrt(6.0 / std::log(4.0));
// Standard deviation of the least blurred image a halved grid holds, in its texels. The finest wave
// a grid holds, of two texels, is then down to a thousandth: what is left is seen by the texels
// alike wherever its crests fall, and so is its square.
constexpr double kFinest = 1.2;
constexpr double kPeak = 0.4724703937105774; // 3 / 4^(4/3)

double linear_of(int code) {
    const double c = code / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double luminance_at(double lightness) {
    return lightness > 8.0 ? std::pow((lightness + 16.0) / 116.0, 3.0) : lightness * 27.0 / 24389.0;
}

using Fixed = std::array<uint32_t, 2>; // 31 bits after the point, and 32 more

Fixed fixed(double luminance) {
    const double high = std::floor(luminance * 0x1p31);
    return {(uint32_t)high, (uint32_t)((luminance * 0x1p31 - high) * 0x1p32)};
}

struct Tables {
    std::array<Fixed, kLightnessSteps> lightness_from;
    std::array<Fixed, 768> luminance_of;
};

Tables tables() {
    Tables t;
    for (int step = 0; step < kLightnessSteps; ++step) t.lightness_from[step] = fixed(luminance_at(step / 200.0));
    constexpr double kShare[3] = {0.2126, 0.7152, 0.0722};
    for (int channel = 0; channel < 3; ++channel)
        for (int code = 0; code < 256; ++code) t.luminance_of[256 * channel + code] = fixed(kShare[channel] * linear_of(code));
    return t;
}

constexpr double kNone = std::numeric_limits<double>::quiet_NaN(); // of a measure without an answer

// The value at a share of a distribution, by nearest rank: `scale` times the number of the first
// count at or below which at least `percent` % of them lie. None if there are none.
template <class T> double percentile(const std::vector<T>& counts, int percent, double scale) {
    uint64_t total = 0;
    for (const T n : counts) total += n;
    if (total == 0) return kNone;
    const uint64_t rank = std::max<uint64_t>(1, total / 100 * (uint64_t)percent + (total % 100 * (uint64_t)percent + 99) / 100);
    uint64_t below = 0;
    size_t i = 0;
    while ((below += counts[i]) < rank) ++i;
    return scale * (double)i;
}

// The taps of a gaussian of `sigma` texels, its middle first. What is asked of them is their
// response to each frequency an image can hold, which sampling the bell misses when it is narrow.
struct Taps {
    int count = 1;
    std::array<float, kMostTaps> offset{}, weight{};
};

Taps gaussian(double sigma) {
    const int radius = std::min(std::max((int)std::ceil(4.0 * sigma), 6), 2 * kMostTaps - 3);
    std::vector<double> w((size_t)radius + 2, 0.0); // and a 0 to pair the last with
    constexpr int kSteps = 512;
    for (int i = 0; i < kSteps; ++i) {
        const double turn = std::numbers::pi * (i + 0.5) / kSteps;
        const double response = std::exp(-0.5 * turn * turn * sigma * sigma) / kSteps;
        for (int n = 0; n <= radius; ++n) w[n] += response * std::cos(turn * n);
    }
    double sum = w[0];
    for (int n = 1; n <= radius; ++n) sum += 2.0 * w[n];
    Taps taps;
    taps.weight[0] = (float)(w[0] / sum);
    const auto add = [&](double offset, double weight) {
        taps.offset[taps.count] = (float)offset;
        taps.weight[taps.count++] = (float)(weight / sum);
    };
    for (int n = 1; n <= radius;) {
        const double both = w[n] + w[n + 1];
        if (w[n] > 0.0 && w[n + 1] >= 0.0 && sigma > 1.0) { // one fetch between two texels
            add(n + w[n + 1] / both, both);
            n += 2;
        } else {
            add(n, w[n]);
            n += 1;
        }
    }
    return taps;
}

int hold_columns(int width, int height) {
    return std::max(1, (int)std::lround((double)width * kHoldRows / height));
}

int groups(int pixels) { return (pixels + kTile - 1) / kTile; }

struct Texture {
    GLuint id = 0;
    int width = 0, height = 0;
    GLenum format = 0;

    void hold(int w, int h, GLenum f) {
        if (w == width && h == height && f == format) return; // set once it is held
        drop();
        glGenTextures(1, &id);
        bind_aside();
        glTexStorage2D(GL_TEXTURE_2D, 1, f, w, h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_MIRRORED_REPEAT);
        check_gl("measure: the GPU cannot hold an image");
        width = w;
        height = h;
        format = f;
    }
    // On a unit no program reads from, so that what a program is set to read stays as it is.
    void bind_aside() const {
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, id);
    }
    void drop() {
        if (id) glDeleteTextures(1, &id);
        *this = {};
    }
    void upload(GLenum layout, GLenum type, const void* data) const {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        bind_aside();
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, layout, type, data);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        check_gl("measure: the GPU did not take an image");
    }
    MeasureMap read() const {
        MeasureMap map{width, height, std::vector<float>((size_t)width * (size_t)height)};
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        bind_aside();
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_FLOAT, map.values.data());
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        return map;
    }
};

struct Program {
    GLuint id = 0;

    void use(const char* pass) {
        if (!id) {
            const std::string source = "#version 430 core\n#define " + std::string(pass) + "\n" + layout_defines() + "#line 1\n" + measure_comp;
            const std::string label = std::string("measure.comp ") + pass;
            id = build_gl_program({{GL_COMPUTE_SHADER, source}}, label.c_str());
            if (!id) throw std::runtime_error("Measurer: " + label + " does not compile on this GPU");
        }
        glUseProgram(id);
    }
    GLint at(const char* name) const { return glGetUniformLocation(id, name); }
    void set(const char* name, bool value) const { glUniform1i(at(name), value); }
    void set(const char* name, int value) const { glUniform1i(at(name), value); }
    void set(const char* name, double value) const { glUniform1f(at(name), (float)value); }
    void set(const char* name, int x, int y) const { glUniform2i(at(name), x, y); }
    // A texture to read, on unit 0, 1 or 2.
    void read(const char* name, int unit, GLuint texture) const {
        glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
        glBindTexture(GL_TEXTURE_2D, texture);
        glUniform1i(at(name), unit);
    }
};

// Run the program over an image of that size, and let what follows see what it wrote.
void over(int width, int height) {
    glDispatchCompute((GLuint)groups(width), (GLuint)groups(height), 1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                    GL_BUFFER_UPDATE_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
}

void write_to(int unit, const Texture& texture) {
    glBindImageTexture((GLuint)unit, texture.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, texture.format);
}

using Sum = std::array<double, 4>;

struct Buffer {
    GLuint id = 0;
    size_t size = 0;

    void hold(size_t bytes) {
        if (size >= bytes) return;
        size = 0;
        if (!id) glGenBuffers(1, &id);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, id);
        glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)bytes, nullptr, GL_DYNAMIC_READ);
        check_gl("measure: the GPU cannot hold a buffer");
        size = bytes;
    }
    void clear(size_t first, size_t count) const { // whole numbers
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, id);
        glClearBufferSubData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, (GLintptr)(first * 4), (GLsizeiptr)(count * 4), GL_RED_INTEGER,
                             GL_UNSIGNED_INT, nullptr);
    }
    // `count` values from the one numbered `first`.
    template <class T> std::vector<T> read(size_t first, size_t count) const {
        std::vector<T> out(count);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, id);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, (GLintptr)(first * sizeof(T)), (GLsizeiptr)(count * sizeof(T)), out.data());
        return out;
    }
    // Of the sums of `count` tiles.
    Sum sum(size_t first, size_t count) const {
        Sum out{};
        for (const auto& tile : read<std::array<float, 4>>(first, count))
            for (size_t k = 0; k < 4; ++k) out[k] += tile[k];
        return out;
    }
};

} // namespace

bool MeasureRequest::add(const std::string& name) {
    bool* const wanted = name == "tone" ? &tone : name == "color" ? &color : name == "detail" ? &detail
                       : name == "edges" ? &edges : name == "hold" ? &hold : name == "separation" ? &separation : nullptr;
    if (wanted) *wanted = true;
    return wanted != nullptr;
}

bool MeasureRequest::add_map(const std::string& name) {
    bool* const wanted = name == "detail" ? &detail_maps : name == "edges" ? &edge_map : name == "hold" ? &hold_map
                       : name == "steps" ? &step_map : name == "against" ? &difference_map : name == "greys" ? &grey_map : nullptr;
    if (wanted) *wanted = true;
    return wanted != nullptr;
}

struct Measurer::Gpu {
    Program pixels, lab, blur, band, shrink, edges, separation;
    Program area, mean, steps, nearest, distance;
    Buffer counts, tiles, tables;
    Texture picture, other, region; // uploaded
    Texture lab_image, grey_map, edge_map, difference_map;
    Texture cells, means, crisp, across, step_map, hold_map;
    struct Level { // a band's grid: the image it starts from, blurred one way, and both
        Texture from, across, coarse, map;
    };
    std::vector<Level> levels;
    // Of what is blurred of lab_image, which has 16 bits: they hold L* to 0.0015. A wide blur of a
    // small region leaves shares of a millionth, by which the rest is divided: that takes floats.
    GLenum lab_format = GL_RGBA16;
    std::map<double, Taps> gaussians; // by their standard deviation in texels

    struct Source {
        GLuint texture;
        bool bytes, bottom_first;
        int width, height;
    };

    ~Gpu();
    void hold(Texture& texture, const Picture& picture);
    void start(int width, int height, const MeasureRequest& request) const;
    Measures measure(const Source& source, const MeasureRequest& request);
    void run_hold(const Source& source, const MeasureRequest& request, Measures& out);
    void read_source(const Program& program, const Source& source, bool whole) const;
    // The bands of an image of that height, from the widest: `Detail::size`.
    static std::vector<double> bands(int height);
    // Take every band's sums; where each band's tiles start, and at the end how many there are.
    std::vector<size_t> run_bands(int width, int height, const std::vector<double>& sizes, bool whole, bool maps);
};

Measurer::Gpu::~Gpu() {
    for (Program* p : {&pixels, &lab, &blur, &band, &shrink, &edges, &separation, &area, &mean, &steps, &nearest, &distance})
        if (p->id) glDeleteProgram(p->id);
    for (Buffer* b : {&counts, &tiles, &tables})
        if (b->id) glDeleteBuffers(1, &b->id);
    for (Texture* t : {&picture, &other, &region, &lab_image, &grey_map, &edge_map, &difference_map,
                       &cells, &means, &crisp, &across, &step_map, &hold_map}) t->drop();
    for (Level& level : levels)
        for (Texture* t : {&level.from, &level.across, &level.coarse, &level.map}) t->drop();
}

// Before anything else: refuse what the GPU cannot hold.
void Measurer::Gpu::start(int width, int height, const MeasureRequest& request) const {
    clear_gl_errors(); // whatever came before is not ours
    GLint side = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &side);
    const auto check_size = [side](int w, int h) {
        if (w > side || h > side)
            throw std::invalid_argument("measure: a picture of " + std::to_string(w) + " x " + std::to_string(h) +
                                        " is too large: this GPU takes " + std::to_string(side) + " pixels a side");
    };
    check_size(width, height);
    if (request.hold || request.hold_map || request.step_map) check_size(hold_columns(width, height), kHoldRows);
}

void Measurer::Gpu::hold(Texture& texture, const Picture& p) {
    const size_t values = (size_t)p.width * (size_t)p.height * 3;
    if (p.floats && !std::all_of(p.floats, p.floats + values, [](float v) { return std::isfinite(v); }))
        throw std::invalid_argument("measure: the picture has values that are not finite");
    texture.hold(p.width, p.height, p.bytes ? GL_RGB8 : GL_RGB32F);
    texture.upload(GL_RGB, p.bytes ? GL_UNSIGNED_BYTE : GL_FLOAT, p.bytes ? (const void*)p.bytes : (const void*)p.floats);
}

void Measurer::Gpu::read_source(const Program& program, const Source& source, bool whole) const {
    program.set("uSize", source.width, source.height);
    program.read("uPicture", 0, source.texture);
    program.set("uBytes", source.bytes);
    program.set("uBottomFirst", source.bottom_first);
    program.set("uWhole", whole);
    program.read("uRegion", 1, whole ? 0 : region.id);
}

std::vector<double> Measurer::Gpu::bands(int height) {
    std::vector<double> sizes;
    for (double size = 1.0; size * height >= 4.0; size *= 0.5) sizes.push_back(size);
    return sizes;
}

std::vector<size_t> Measurer::Gpu::run_bands(int width, int height, const std::vector<double>& sizes, bool whole, bool maps) {
    const auto spread = [&](const Program& program, double sigma, bool along_x, const Texture& image) {
        auto known = gaussians.find(sigma);
        if (known == gaussians.end()) {
            if (gaussians.size() > 1000) gaussians.clear(); // pictures of many sizes
            known = gaussians.emplace(sigma, gaussian(sigma)).first;
        }
        const Taps& taps = known->second;
        program.set("uTaps", taps.count);
        glUniform1fv(program.at("uOffset"), taps.count, taps.offset.data());
        glUniform1fv(program.at("uWeight"), taps.count, taps.weight.data());
        glUniform2f(program.at("uStep"), along_x ? 1.0f / (float)image.width : 0.0f, along_x ? 0.0f : 1.0f / (float)image.height);
        program.read("uImage", 0, image.id);
    };
    // One direction of a blur by `sigma` pixels of the picture.
    const auto blur_into = [&](const Texture& image, const Texture& to, double sigma, bool along_x) {
        blur.use("BLUR");
        blur.set("uSize", to.width, to.height);
        spread(blur, sigma * (along_x ? (double)image.width / width : (double)image.height / height), along_x, image);
        write_to(0, to);
        over(to.width, to.height);
    };

    // From the finest band up. Each grid is the picture's halved as often as leaves the image a band
    // starts from kFinest texels to its standard deviation.
    const int count = (int)sizes.size();
    levels.resize(std::max(levels.size(), sizes.size()));
    std::vector<std::array<int, 2>> grids;
    std::vector<size_t> starts{0};
    for (int i = 0; i < count; ++i) {
        const double sigma = sizes[count - 1 - i] * height / kPeriod;
        int halved = 1;
        while (sigma / (2 * halved) >= kFinest) halved *= 2;
        grids.push_back({(width + halved - 1) / halved, (height + halved - 1) / halved});
        starts.push_back(starts.back() + (size_t)groups(grids[i][0]) * (size_t)groups(grids[i][1]));
    }
    tiles.hold(starts.back() * 4 * sizeof(float));
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, tiles.id);

    const Texture* from = nullptr;
    for (int i = 0; i < count; ++i) {
        Level& level = levels[i];
        const auto [w, h] = grids[i];
        const double sigma = sizes[count - 1 - i] * height / kPeriod;
        level.across.hold(w, h, lab_format);
        level.coarse.hold(w, h, lab_format);
        if (i == 0) { // a pixel is already a blur: the mean over its square, of variance 1/12
            level.from.hold(w, h, lab_format);
            const double rest = std::sqrt(sigma * sigma - 1.0 / 12.0);
            blur_into(lab_image, level.across, rest, true);
            blur_into(level.across, level.from, rest, false);
            from = &level.from;
        } else if (from->width != w || from->height != h) {
            level.from.hold(w, h, lab_format);
            shrink.use("SHRINK");
            shrink.set("uSize", w, h);
            shrink.read("uImage", 0, from->id);
            write_to(0, level.from);
            over(w, h);
            from = &level.from;
        }
        // Twice the standard deviation: three times the variance is still to come.
        blur_into(*from, level.across, std::numbers::sqrt3 * sigma, true);
        band.use("BAND");
        band.set("uSize", w, h);
        spread(band, std::numbers::sqrt3 * sigma * h / height, false, level.across);
        band.read("uFiner", 1, from->id);
        glUniform1ui(band.at("uFirstTile"), (GLuint)starts[i]);
        // Below float precision relative to one pixel's peak contribution,
        // roundoff in the mask dominates the normalized color. A wide band
        // spreads even a single pixel over ~2 pi sigma² source pixels.
        const double peak = 1.0 / (2.0 * std::numbers::pi * sigma * sigma);
        band.set("uMinShare", std::max(1e-12, peak * std::numeric_limits<float>::epsilon()));
        band.set("uMap", maps);
        band.set("uWhole", whole);
        band.read("uRegion", 2, whole ? 0 : region.id);
        write_to(0, level.coarse);
        if (maps) {
            level.map.hold(w, h, GL_R32F);
            write_to(1, level.map);
        }
        over(w, h);
        from = &level.coarse;
    }
    return starts;
}

void Measurer::Gpu::run_hold(const Source& source, const MeasureRequest& request, Measures& out) {
    const int w = hold_columns(source.width, source.height), h = kHoldRows;
    const auto pass = [&](Program& program, const char* name, const Texture& input) {
        program.use(name);
        program.set("uSize", w, h);
        program.read("uImage", 0, input.id);
    };

    cells.hold(w, h, GL_RGBA32F);
    area.use("AREA");
    read_source(area, source, !request.region);
    area.set("uGrid", w, h);
    write_to(0, cells);
    over(w, h);

    means.hold(w, h, GL_RGBA32F);
    pass(mean, "MEAN", cells);
    write_to(0, means);
    over(w, h);

    const bool wanted = request.hold || request.hold_map;
    pass(steps, "STEPS", means);
    steps.set("uMap", request.step_map);
    steps.set("uHold", wanted);
    if (request.step_map) {
        step_map.hold(w, h, GL_R32F);
        write_to(1, step_map);
    }
    if (wanted) {
        crisp.hold(w, h, GL_R8);
        write_to(0, crisp);
    }
    over(w, h);
    if (request.step_map) out.step_map = step_map.read();
    if (!wanted) return;

    across.hold(w, h, GL_R32F);
    pass(nearest, "NEAREST", crisp);
    nearest.set("uFar", kFar);
    write_to(0, across);
    over(w, h);

    const size_t count = (size_t)groups(w) * (size_t)groups(h);
    tiles.hold(count * 4 * sizeof(float));
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, tiles.id);
    pass(distance, "HOLD", across);
    distance.read("uArea", 1, cells.id);
    distance.set("uFar", kFar);
    distance.set("uMap", request.hold_map);
    if (request.hold_map) {
        hold_map.hold(w, h, GL_R32F);
        write_to(0, hold_map);
    }
    over(w, h);
    const Sum sum = tiles.sum(0, count);
    out.hold = Hold{sum[0] / sum[2], sum[1] / sum[2]};
    if (request.hold_map) out.hold_map = hold_map.read();
}

Measures Measurer::Gpu::measure(const Source& source, const MeasureRequest& request) {
    const int width = source.width, height = source.height;
    const bool detail = request.detail || request.detail_maps, edge = request.edges || request.edge_map;
    const bool in_pixels = request.tone || request.color || request.against || request.grey_map;
    const bool steps_wanted = request.hold || request.hold_map || request.step_map;
    if (request.difference_map && !request.against)
        throw std::invalid_argument("measure: the against map needs a second picture");
    if (!in_pixels && !detail && !edge && !steps_wanted && !request.separation)
        throw std::invalid_argument("measure: nothing is asked for");
    if (request.separation && !request.region)
        throw std::invalid_argument("measure: separation is of a region, and none is given");
    if (request.against && (request.against->width != width || request.against->height != height))
        throw std::invalid_argument("measure: the two pictures are not of one size");
    const size_t pixel_count = (size_t)width * (size_t)height;
    const bool whole = !request.region;

    if (request.tone && tables.size == 0) {
        const Tables t = ::tables();
        tables.hold(sizeof t);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof t, &t);
    }
    const int cell_rows = std::min(kCellRows, height);
    const int cell_columns = std::clamp((int)std::lround((double)width * cell_rows / height), 1, width);
    const size_t count_size = (size_t)kCells + (size_t)cell_rows * (size_t)cell_columns;
    counts.hold(count_size * sizeof(uint32_t));
    if (request.tone) counts.clear(kLightness, 2 * kLightnessSteps);
    if (request.color) counts.clear(kChroma, kHues * kChromaLevels);
    if (request.against) counts.clear(kDifference, kDifferenceLevels);
    if (request.separation) counts.clear(kSeparations, kDifferenceLevels);
    if (edge) counts.clear(kWidths, count_size - kWidths);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, counts.id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, tables.id);
    if (request.region) {
        std::vector<uint8_t> mask(pixel_count);
        std::transform(request.region, request.region + pixel_count, mask.begin(), [](uint8_t v) { return v ? 255 : 0; });
        region.hold(width, height, GL_R8);
        region.upload(GL_RED, GL_UNSIGNED_BYTE, mask.data());
    }

    Measures out;
    out.height = height;
    Sum opponent{};
    double differences = 0.0; // squared
    if (in_pixels) {
        const size_t tile_count = (size_t)groups(width) * (size_t)groups(height);
        tiles.hold(2 * tile_count * 4 * sizeof(float));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, tiles.id);
        if (request.against) hold(other, *request.against);
        pixels.use("PIXELS");
        read_source(pixels, source, whole);
        pixels.set("uTone", request.tone);
        pixels.set("uColor", request.color);
        pixels.set("uGreys", request.grey_map);
        pixels.set("uAgainst", request.against.has_value());
        pixels.set("uDifferenceMap", request.difference_map);
        if (request.difference_map) {
            difference_map.hold(width, height, GL_R32F);
            write_to(1, difference_map);
        }
        pixels.read("uOther", 2, request.against ? other.id : 0);
        if (request.grey_map) {
            grey_map.hold(width, height, GL_R8);
            write_to(0, grey_map);
        }
        over(width, height);
        if (request.color) opponent = tiles.sum(0, tile_count);
        if (request.against) differences = tiles.sum(tile_count, tile_count)[0];
        if (request.difference_map) out.difference_map = difference_map.read();
        if (request.grey_map) out.grey_map = grey_map.read();
    }

    if (steps_wanted) run_hold(source, request, out);
    if (detail || edge) {
        lab_format = whole ? GL_RGBA16 : GL_RGBA32F;
        lab_image.hold(width, height, GL_RGBA16);
        lab.use("LAB");
        read_source(lab, source, whole);
        write_to(0, lab_image);
        over(width, height);
    }
    if (edge) {
        const double widest = kWidestEdge * height;
        edges.use("EDGES");
        edges.set("uSize", width, height);
        edges.read("uLab", 0, lab_image.id);
        edges.set("uHeight", (double)height);
        edges.set("uWidest", widest);
        // At 45 degrees the edge is that much wider along a row.
        edges.set("uReach", std::max(2, (int)std::ceil(widest * std::numbers::sqrt2)));
        edges.set("uCells", cell_columns, cell_rows);
        edges.set("uMap", request.edge_map);
        if (request.edge_map) {
            edge_map.hold(width, height, GL_R32F);
            write_to(0, edge_map);
        }
        over(width, height);
        if (request.edge_map) {
            out.edge_map = edge_map.read();
            if (request.region)
                for (size_t i = 0; i < pixel_count; ++i)
                    if (!request.region[i]) out.edge_map->values[i] = (float)kNone;
        }
    }
    if (detail) {
        Detail& d = out.detail.emplace();
        d.size = bands(height);
        const std::vector<size_t> starts = run_bands(width, height, d.size, whole, request.detail_maps);
        const size_t count = d.size.size();
        d.lightness.resize(count);
        d.color.resize(count);
        for (size_t i = 0; i < count; ++i) { // the finest was taken first
            const Sum sum = tiles.sum(starts[i], starts[i + 1] - starts[i]);
            d.lightness[count - 1 - i] = std::sqrt(sum[0] / sum[2]) / kPeak;
            d.color[count - 1 - i] = std::sqrt(sum[1] / sum[2]) / kPeak;
        }
        if (request.detail_maps) {
            out.detail_maps.emplace();
            for (size_t i = count; i-- > 0;) {
                out.detail_maps->push_back(levels[i].map.read());
                for (float& v : out.detail_maps->back().values) v /= (float)kPeak;
            }
        }
    }
    if (request.separation) {
        separation.use("SEPARATION");
        read_source(separation, source, whole);
        separation.set("uRadius", std::max(1.0, kOutlineRadius * height));
        over(width, height);
    }

    if (request.tone) {
        Tone& t = out.tone.emplace();
        const std::vector<uint32_t> steps = counts.read<uint32_t>(kLightness, 2 * kLightnessSteps);
        std::vector<uint32_t> hundredths(kLightnessSteps / 2 + 1);
        double n = 0.0, sum = 0.0, squares = 0.0, dark = 0.0, clipped = 0.0;
        for (int i = 0; i < kLightnessSteps; ++i) {
            const uint32_t at_maximum = steps[kLightnessSteps + i], here = steps[i] + at_maximum;
            const int nearest = (i + 1) / 2;
            const double value = 0.01 * nearest;
            hundredths[nearest] += here;
            n += here;
            clipped += at_maximum;
            sum += here * value;
            squares += here * value * value;
            if (i < 1000) dark += here;
            t.histogram[std::min(i / 200, 99)] += here;
        }
        t.mean = sum / n;
        t.deviation = n > 0.0 ? std::sqrt(std::max(0.0, squares / n - t.mean * t.mean)) : kNone;
        const auto at = [&](int percent) { return percentile(hundredths, percent, 1.0) / 100.0; };
        t.p1 = at(1);
        t.p5 = at(5);
        t.p50 = at(50);
        t.p95 = at(95);
        t.p99 = at(99);
        t.clipped = clipped / n;
        t.dark = dark / n;
    }
    if (request.color) {
        Colors& c = out.color.emplace();
        const std::vector<uint32_t> levels_of_hues = counts.read<uint32_t>(kChroma, kHues * kChromaLevels);
        std::vector<uint32_t> levels_of(kChromaLevels);
        double n = 0.0, total = 0.0;
        for (int hue = 0; hue < kHues; ++hue)
            for (int i = 0; i < kChromaLevels; ++i) {
                const uint32_t here = levels_of_hues[hue * kChromaLevels + i];
                levels_of[i] += here;
                n += here;
                c.hues[hue] += 0.0005 * i * here;
            }
        for (double hue : c.hues) total += hue;
        c.chroma = total / n;
        if (total > 0.0 || n == 0.0)
            for (double& hue : c.hues) hue /= total;
        c.chroma_p95 = percentile(levels_of, 95, 0.0005);
        const double rg = opponent[0] / n, yb = opponent[1] / n;
        const auto variance = [&](double squares, double mean) { return n > 0.0 ? std::max(0.0, squares / n - mean * mean) : kNone; };
        c.colorfulness = std::sqrt(variance(opponent[2], rg) + variance(opponent[3], yb)) + 0.3 * std::sqrt(rg * rg + yb * yb);
    }
    if (request.against) {
        const std::vector<uint32_t> levels_of = counts.read<uint32_t>(kDifference, kDifferenceLevels);
        const double n = std::accumulate(levels_of.begin(), levels_of.end(), 0.0);
        out.against = Difference{std::sqrt(differences / n), percentile(levels_of, 95, 1e-4), percentile(levels_of, 99, 1e-4)};
    }
    if (request.separation) {
        const std::vector<uint32_t> levels_of = counts.read<uint32_t>(kSeparations, kDifferenceLevels);
        const auto at = [&](int percent) { return percentile(levels_of, percent, 1e-4); };
        out.separation = Separation{at(10), at(50), at(90)};
    }
    if (edge) {
        const std::vector<uint32_t> words = counts.read<uint32_t>(kWidths, count_size - kWidths);
        std::vector<uint64_t> widths(kWidthBins);
        for (int i = 0; i < kWidthBins; ++i) widths[i] = words[2 * i] + ((uint64_t)words[2 * i + 1] << 32);
        const auto at = [&](int percent) { return std::exp2((percentile(widths, percent, 1.0) + 0.5) / kWidthBinsPerOctave - kWidthOctavesBelow) / height; };
        // The cells the region has a pixel in.
        std::vector<uint8_t> held((size_t)cell_rows * (size_t)cell_columns, whole);
        if (!whole)
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                    if (request.region[(size_t)y * (size_t)width + (size_t)x])
                        held[(size_t)(y * cell_rows / height) * (size_t)cell_columns + (size_t)(x * cell_columns / width)] = 1;
        double cells = 0.0, with_edge = 0.0;
        for (size_t i = 0; i < held.size(); ++i) {
            cells += held[i];
            with_edge += words[2 * kWidthBins + i];
        }
        out.edges = Edges{at(10), at(50), at(90), with_edge / cells};
    }
    glUseProgram(0);
    glActiveTexture(GL_TEXTURE0);
    check_gl("measure: the GPU failed to measure it");
    return out;
}

Measurer::Measurer() = default;
Measurer::~Measurer() = default;

Measures Measurer::measure(GLuint texture, int width, int height, const MeasureRequest& request) {
    if (!gpu_) gpu_ = std::make_unique<Gpu>();
    gpu_->start(width, height, request);
    return gpu_->measure({texture, true, true, width, height}, request);
}

Measures Measurer::measure(const Picture& picture, const MeasureRequest& request) {
    if (picture.width < 1 || picture.height < 1 || !picture.bytes == !picture.floats)
        throw std::invalid_argument("measure: there is no picture");
    if (!gpu_) gpu_ = std::make_unique<Gpu>();
    gpu_->start(picture.width, picture.height, request);
    gpu_->hold(gpu_->picture, picture);
    return gpu_->measure({gpu_->picture.id, picture.bytes != nullptr, false, picture.width, picture.height}, request);
}
