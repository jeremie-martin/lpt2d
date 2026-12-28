#include "measure.h"

#include "gl_shader_utils.h"
#include "shaders.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace {

// Where each histogram starts in the buffer of counts; as in measure.comp.
constexpr int kLightnessLevels = 10001; // a hundredth of L*
constexpr int kChromaLevels = 701;      // 0.0005 of Oklab; no colour of sRGB has more than 0.33
constexpr int kHues = 36;
constexpr int kDifferenceLevels = 10001; // a ten-thousandth of Oklab
constexpr int kWidthBins = 1024; // a 64th of an octave
constexpr double kWidthBinsPerOctave = 64.0, kWidthOctaves = 14.0;
constexpr int kLightness = 0; // of the pixels that are not clipped, then of those that are
constexpr int kChroma = kLightness + 2 * kLightnessLevels; // of each hue in turn
constexpr int kDifference = kChroma + kHues * kChromaLevels;
constexpr int kSeparations = kDifference + kDifferenceLevels;
constexpr int kWidths = kSeparations + kDifferenceLevels;
constexpr int kCells = kWidths + kWidthBins;

constexpr int kCellRows = 32;            // of a frame, for the share that has an edge
constexpr double kWidestEdge = 0.03;     // of the height
constexpr double kOutlineRadius = 0.01;  // of the height: how far each side of an outline is looked at
constexpr int kTile = 16;                // the shader's work group
constexpr int kMostTaps = 24;            // of a blur, on one side
constexpr double kLuminance = 2147483648.0; // of white, in the shader's whole numbers

// A band is the difference of two gaussians, the wider twice the other. It answers most to a sine
// wave whose period is this many times the narrower one's standard deviation, by this much.
const double kPeriod = std::numbers::pi * std::sqrt(6.0 / std::log(4.0));
constexpr double kFinest = 0.6; // standard deviation of the least blurred image a grid holds, in texels
constexpr double kPeak = 0.4724703937105774; // 3 / 4^(4/3)

double linear_of(int code) {
    const double c = code / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double luminance_at(double lightness) {
    return lightness > 8.0 ? std::pow((lightness + 16.0) / 116.0, 3.0) : lightness * 27.0 / 24389.0;
}

struct Tables {
    std::array<uint32_t, kLightnessLevels + 1> lightness_from;
    std::array<uint32_t, 768> luminance_of;
};

Tables tables() {
    Tables t;
    for (int level = 0; level < kLightnessLevels; ++level)
        t.lightness_from[level] = level == 0 ? 0u : (uint32_t)std::ceil(kLuminance * luminance_at((level - 0.5) / 100.0));
    t.lightness_from[kLightnessLevels] = std::numeric_limits<uint32_t>::max();
    constexpr double kShare[3] = {0.2126, 0.7152, 0.0722};
    for (int channel = 0; channel < 3; ++channel)
        for (int code = 0; code < 256; ++code)
            t.luminance_of[256 * channel + code] = (uint32_t)std::llround(kLuminance * kShare[channel] * linear_of(code));
    return t;
}

// The value at a share of a distribution, by nearest rank: the first at or below which at least
// `percent` % of the counts lie.
int percentile(const uint32_t* counts, int size, int percent) {
    uint64_t total = 0;
    for (int i = 0; i < size; ++i) total += counts[i];
    const uint64_t rank = std::max<uint64_t>(1, (total * (uint64_t)percent + 99) / 100);
    uint64_t below = 0;
    for (int i = 0; i < size; ++i)
        if ((below += counts[i]) >= rank) return i;
    return size - 1;
}

// The taps of a gaussian of `sigma` texels, its middle first. What is asked of them is their
// response to each frequency an image can hold, which sampling the bell misses when it is narrow.
struct Taps {
    int count = 1;
    std::array<float, kMostTaps> offset{}, weight{};
};

Taps gaussian(double sigma) {
    const int radius = std::min(std::max((int)std::ceil(3.5 * sigma), 6), 2 * kMostTaps - 3);
    std::vector<double> w((size_t)radius + 2, 0.0); // and a 0 to pair the last with
    constexpr int kSteps = 512;
    for (int n = 0; n <= radius; ++n)
        for (int i = 0; i < kSteps; ++i) {
            const double f = 0.5 * (i + 0.5) / kSteps, turn = 2.0 * std::numbers::pi * f;
            w[n] += std::exp(-0.5 * turn * turn * sigma * sigma) * std::cos(turn * n) / kSteps;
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

int groups(int pixels) { return (pixels + kTile - 1) / kTile; }

struct Texture {
    GLuint id = 0;
    int width = 0, height = 0;
    GLenum format = 0;

    void hold(int w, int h, GLenum f) {
        if (id && w == width && h == height && f == format) return;
        drop();
        glGenTextures(1, &id);
        bind_aside();
        glTexStorage2D(GL_TEXTURE_2D, 1, f, w, h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_MIRRORED_REPEAT);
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
            const std::string source = "#version 430 core\n#define " + std::string(pass) + "\n#line 1\n" + measure_comp;
            const std::string label = std::string("measure.comp ") + pass;
            const GLuint shader = compile_gl_shader(GL_COMPUTE_SHADER, source.c_str(), label.c_str());
            id = shader ? link_gl_compute(shader, label.c_str()) : 0;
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
        if (id && size >= bytes) return;
        if (!id) glGenBuffers(1, &id);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, id);
        glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)bytes, nullptr, GL_DYNAMIC_READ);
        size = bytes;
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
                       : name == "edges" ? &edges : name == "separation" ? &separation : nullptr;
    if (wanted) *wanted = true;
    return wanted != nullptr;
}

bool MeasureRequest::add_map(const std::string& name) {
    bool* const wanted = name == "detail" ? &detail_maps : name == "edges" ? &edge_map : name == "greys" ? &grey_map : nullptr;
    if (wanted) *wanted = true;
    return wanted != nullptr;
}

struct Measurer::Gpu {
    Program pixels, lab, blur, band, shrink, edges, separation;
    Buffer counts, tiles, tables;
    Texture picture, other, region; // uploaded
    Texture lab_image, grey_map, edge_map;
    struct Level { // a band's grid: the image it starts from, blurred one way, and both
        Texture from, across, coarse, map;
    };
    std::vector<Level> levels;

    struct Source {
        GLuint texture;
        bool bytes, bottom_first;
        int width, height;
    };

    ~Gpu();
    void hold(Texture& texture, const Picture& picture);
    Measures measure(const Source& source, const MeasureRequest& request);
    void read_source(const Program& program, const Source& source, bool whole) const;
    // The bands of an image of that height, from the widest: `Detail::size`.
    static std::vector<double> bands(int height);
    // Take every band's sums; where each band's tiles start, and at the end how many there are.
    std::vector<size_t> run_bands(int width, int height, const std::vector<double>& sizes, bool maps);
};

Measurer::Gpu::~Gpu() {
    for (Program* p : {&pixels, &lab, &blur, &band, &shrink, &edges, &separation})
        if (p->id) glDeleteProgram(p->id);
    for (Buffer* b : {&counts, &tiles, &tables})
        if (b->id) glDeleteBuffers(1, &b->id);
    for (Texture* t : {&picture, &other, &region, &lab_image, &grey_map, &edge_map}) t->drop();
    for (Level& level : levels)
        for (Texture* t : {&level.from, &level.across, &level.coarse, &level.map}) t->drop();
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
    for (double size = 1.0; size * height >= 4.0; size *= 0.5) sizes.push_back(size); // a period of four pixels: kFinest
    return sizes;
}

std::vector<size_t> Measurer::Gpu::run_bands(int width, int height, const std::vector<double>& sizes, bool maps) {
    const auto spread = [](const Program& program, double sigma, bool along_x, const Texture& image) {
        const Taps taps = gaussian(sigma);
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
    // starts from kFinest texels to its standard deviation. That is few, but the image is read at
    // the texels' own places and not between them, and what they miss of it the blur that follows removes.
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
        level.across.hold(w, h, GL_RGBA16);
        level.coarse.hold(w, h, GL_RGBA16);
        if (i == 0) { // a pixel is already a blur: the mean over its square, of variance 1/12
            level.from.hold(w, h, GL_RGBA16);
            const double rest = std::sqrt(sigma * sigma - 1.0 / 12.0);
            blur_into(lab_image, level.across, rest, true);
            blur_into(level.across, level.from, rest, false);
            from = &level.from;
        } else if (from->width != w || from->height != h) {
            level.from.hold(w, h, GL_RGBA16);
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
        band.set("uMap", maps);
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

Measures Measurer::Gpu::measure(const Source& source, const MeasureRequest& request) {
    const int width = source.width, height = source.height;
    const bool detail = request.detail || request.detail_maps, edge = request.edges || request.edge_map;
    const bool in_pixels = request.tone || request.color || request.against || request.grey_map;
    if (!in_pixels && !detail && !edge && !request.separation)
        throw std::invalid_argument("measure: nothing is asked for");
    if (request.separation && !request.region)
        throw std::invalid_argument("measure: separation is of a region, and none is given");
    if (request.against && (request.against->width != width || request.against->height != height))
        throw std::invalid_argument("measure: the two pictures are not of one size");
    const size_t pixel_count = (size_t)width * (size_t)height;
    if (request.region && std::all_of(request.region, request.region + pixel_count, [](uint8_t v) { return v == 0; }))
        throw std::invalid_argument("measure: the region is empty");
    const bool whole = !request.region;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    glGetError(); // whatever came before is not ours

    if (!tables.id) {
        const Tables t = ::tables();
        tables.hold(sizeof t);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof t, &t);
    }
    const int cell_rows = std::min(kCellRows, height);
    const int cell_columns = std::clamp((int)std::lround((double)width * cell_rows / height), 1, width);
    const size_t count_size = (size_t)kCells + (size_t)cell_rows * (size_t)cell_columns;
    counts.hold(count_size * sizeof(uint32_t));
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, counts.id);
    glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, counts.id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, tables.id);
    if (request.region) {
        std::vector<uint8_t> mask(pixel_count);
        std::transform(request.region, request.region + pixel_count, mask.begin(), [](uint8_t v) { return v ? 255 : 0; });
        region.hold(width, height, GL_R8);
        region.upload(GL_RED, GL_UNSIGNED_BYTE, mask.data());
    }

    Measures out;
    Sum opponent{};
    if (in_pixels) {
        const size_t tile_count = (size_t)groups(width) * (size_t)groups(height);
        tiles.hold(tile_count * 4 * sizeof(float));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, tiles.id);
        if (request.against) hold(other, *request.against);
        pixels.use("PIXELS");
        read_source(pixels, source, whole);
        pixels.set("uTone", request.tone);
        pixels.set("uColor", request.color);
        pixels.set("uGreys", request.grey_map);
        pixels.set("uAgainst", request.against.has_value());
        pixels.read("uOther", 2, request.against ? other.id : 0);
        if (request.grey_map) {
            grey_map.hold(width, height, GL_R8);
            write_to(0, grey_map);
        }
        over(width, height);
        if (request.color) opponent = tiles.sum(0, tile_count);
        if (request.grey_map) out.grey_map = grey_map.read();
    }

    if (detail || edge) {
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
        if (request.edge_map) out.edge_map = edge_map.read();
    }
    if (detail) {
        Detail& d = out.detail.emplace();
        d.size = bands(height);
        const std::vector<size_t> starts = run_bands(width, height, d.size, request.detail_maps);
        const size_t count = d.size.size();
        d.lightness.resize(count);
        d.color.resize(count);
        for (size_t i = 0; i < count; ++i) { // the finest was taken first
            const Sum sum = tiles.sum(starts[i], starts[i + 1] - starts[i]);
            d.lightness[count - 1 - i] = std::sqrt(sum[0] / sum[2]) / kPeak;
            d.color[count - 1 - i] = std::sqrt(sum[1] / sum[2]) / kPeak;
        }
        if (request.detail_maps)
            for (size_t i = count; i-- > 0;) {
                out.detail_maps.push_back(levels[i].map.read());
                for (float& v : out.detail_maps.back().values) v /= (float)kPeak;
            }
    }
    if (request.separation) {
        separation.use("SEPARATION");
        read_source(separation, source, whole);
        separation.set("uRadius", std::max(1.0, kOutlineRadius * height));
        over(width, height);
    }

    const std::vector<uint32_t> count = counts.read<uint32_t>(0, count_size);
    glUseProgram(0);
    glActiveTexture(GL_TEXTURE0);
    if (const GLenum error = glGetError(); error != GL_NO_ERROR)
        throw std::runtime_error("measure: the GPU refused it (OpenGL error " + std::to_string(error) + ")");

    if (request.tone) {
        Tone& t = out.tone.emplace();
        std::vector<uint32_t> levels_of(kLightnessLevels);
        double n = 0.0, sum = 0.0, squares = 0.0, dark = 0.0, clipped = 0.0;
        for (int i = 0; i < kLightnessLevels; ++i) {
            const uint32_t at_maximum = count[kLightness + kLightnessLevels + i];
            levels_of[i] = count[kLightness + i] + at_maximum;
            const double pixels_here = levels_of[i], value = 0.01 * i;
            n += pixels_here;
            clipped += at_maximum;
            sum += pixels_here * value;
            squares += pixels_here * value * value;
            if (i < 500) dark += pixels_here;
            t.histogram[std::min(i / 100, 99)] += levels_of[i];
        }
        t.mean = sum / n;
        t.deviation = std::sqrt(std::max(0.0, squares / n - t.mean * t.mean));
        const auto at = [&](int percent) { return percentile(levels_of.data(), kLightnessLevels, percent) / 100.0; };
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
        std::vector<uint32_t> levels_of(kChromaLevels);
        double n = 0.0, total = 0.0;
        for (int hue = 0; hue < kHues; ++hue)
            for (int i = 0; i < kChromaLevels; ++i) {
                const uint32_t pixels_here = count[kChroma + hue * kChromaLevels + i];
                levels_of[i] += pixels_here;
                n += pixels_here;
                c.hues[hue] += 0.0005 * i * pixels_here;
            }
        for (double hue : c.hues) total += hue;
        c.chroma = total / n;
        if (total > 0.0)
            for (double& hue : c.hues) hue /= total;
        c.chroma_p95 = 0.0005 * percentile(levels_of.data(), kChromaLevels, 95);
        const double rg = opponent[0] / n, yb = opponent[1] / n;
        const double spread = std::max(0.0, opponent[2] / n - rg * rg) + std::max(0.0, opponent[3] / n - yb * yb);
        c.colorfulness = std::sqrt(spread) + 0.3 * std::sqrt(rg * rg + yb * yb);
    }
    if (request.against) {
        const auto at = [&](int percent) { return percentile(&count[kDifference], kDifferenceLevels, percent) / 1e4; };
        double n = 0.0, squares = 0.0;
        for (int i = 0; i < kDifferenceLevels; ++i) {
            n += count[kDifference + i];
            squares += 1e-8 * i * i * count[kDifference + i];
        }
        out.against = Difference{std::sqrt(squares / n), at(95), at(99)};
    }
    if (request.separation) {
        const uint32_t* const levels_of = &count[kSeparations];
        if (std::all_of(levels_of, levels_of + kDifferenceLevels, [](uint32_t v) { return v == 0; }))
            throw std::invalid_argument("measure: the region has no outline in the frame");
        const auto at = [&](int percent) { return percentile(levels_of, kDifferenceLevels, percent) / 1e4; };
        out.separation = Separation{at(10), at(50), at(90)};
    }
    if (edge) {
        const uint32_t* const widths = &count[kWidths];
        const bool none = std::all_of(widths, widths + kWidthBins, [](uint32_t v) { return v == 0; });
        const auto at = [&](int percent) {
            return none ? nan : std::exp2((percentile(widths, kWidthBins, percent) + 0.5) / kWidthBinsPerOctave - kWidthOctaves);
        };
        double cells = 0.0, with_edge = 0.0;
        for (size_t i = (size_t)kCells; i < count_size; ++i) {
            cells += count[i] != 0;
            with_edge += (count[i] & 2u) != 0;
        }
        out.edges = Edges{at(10), at(50), at(90), with_edge / cells};
    }
    return out;
}

Measurer::Measurer() = default;
Measurer::~Measurer() = default;

Measures Measurer::measure(GLuint texture, int width, int height, const MeasureRequest& request) {
    if (!gpu_) gpu_ = std::make_unique<Gpu>();
    return gpu_->measure({texture, true, true, width, height}, request);
}

Measures Measurer::measure(const Picture& picture, const MeasureRequest& request) {
    if (picture.width < 1 || picture.height < 1 || !picture.bytes == !picture.floats)
        throw std::invalid_argument("measure: there is no picture");
    if (!gpu_) gpu_ = std::make_unique<Gpu>();
    gpu_->hold(gpu_->picture, picture);
    return gpu_->measure({gpu_->picture.id, picture.bytes != nullptr, false, picture.width, picture.height}, request);
}
