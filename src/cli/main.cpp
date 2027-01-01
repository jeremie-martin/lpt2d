#include "export.h"
#include "color.h"
#include "renderer.h"
#include "scene.h"
#include "scenes.h"
#include "serialize.h"
#include "session.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

struct CliOverrides {
    std::optional<int> width, height;
    std::optional<int64_t> rays;
    std::optional<int> batch, depth;
    std::optional<float> intensity;
    std::optional<SeedMode> seed_mode;
    std::optional<bool> denoise;
    std::optional<FilmStyle> style;
    std::vector<std::pair<float Look::*, float>> look;
    std::optional<std::array<float, 3>> background, curve;
    std::optional<Vec2> shadow_tone, highlight_tone;

    void apply_to(Shot& shot) const {
        if (width) shot.canvas.width = *width;
        if (height) shot.canvas.height = *height;
        if (rays) shot.trace.rays = *rays;
        if (batch) shot.trace.batch = *batch;
        if (depth) shot.trace.depth = *depth;
        if (intensity) shot.trace.intensity = *intensity;
        if (seed_mode) shot.trace.seed_mode = *seed_mode;
        if (denoise) shot.trace.denoise = *denoise;
        for (const auto& [field, value] : look) shot.look.*field = value;
        if (style) shot.look.style = *style;
        if (curve) shot.look.curve = *curve;
        if (shadow_tone) shot.look.shadow_tone = *shadow_tone;
        if (highlight_tone) shot.look.highlight_tone = *highlight_tone;
        if (background) shot.look.background = *background;
    }
};

static auto look_field(std::string_view flag) -> float Look::* {
    float Look::*result = nullptr;
    look_fields([&]<class T>(const char* name, T Look::*field) {
        if constexpr (std::is_same_v<T, float>) {
            std::string option = field == &Look::depth ? "--look-depth" : std::string("--") + name;
            std::replace(option.begin(), option.end(), '_', '-');
            if (flag == option) result = field;
        }
    });
    return result;
}

template <typename T = int>
static T integer(std::string_view text) {
    T value;
    const char* end = text.data() + text.size();
    const auto [next, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || next != end)
        throw std::invalid_argument("Expected an integer in range, got '" + std::string(text) + "'");
    return value;
}

template <size_t N>
static std::array<float, N> numbers(const char* text, bool repeat_first = false) {
    std::array<float, N> values;
    for (size_t i = 0; i < N; ++i) {
        char* end;
        values[i] = std::strtof(text, &end);
        if (!std::isfinite(values[i])) throw std::invalid_argument("Expected a finite number");
        if (repeat_first && i == 0 && end != text && *end == '\0') {
            std::fill(values.begin() + i + 1, values.end(), values[0]);
            return values;
        }
        if (end == text || *end != (i + 1 == N ? '\0' : ',')) {
            if (N == 1) std::cerr << "Expected a number\n";
            else std::cerr << "Expected " << N << " numbers separated by commas\n";
            std::exit(1);
        }
        text = end + 1;
    }
    return values;
}

static void print_usage() {
    std::cerr << "Usage: lpt2d-cli [options]\n"
              << "  --scene <name-or-path>   Built-in name or path to .json file (default: three_spheres)\n"
              << "  --output <path>          Output PNG (default: output.png)\n"
              << "  --save-shot <path>       Save the resolved shot JSON via the C++ serializer and exit\n"
              << "  --width <int>            Width (overrides shot canvas)\n"
              << "  --height <int>           Height (overrides shot canvas)\n"
              << "  --rays <int>             Total rays (overrides shot trace)\n"
              << "  --batch <int>            Rays per batch (overrides shot trace)\n"
              << "  --depth <int>            Max ray depth (overrides shot trace)\n"
              << "  --seed-mode <mode>       deterministic|decorrelated (overrides shot trace)\n"
              << "  --denoise, --no-denoise  Show what about ten times the rays would give, or what these give\n"
              << "  --frame <int>      Runtime frame index for decorrelated seed mode (default: 0)\n"
              << "  --style <name>           film|agx|aces2|neutral (overrides shot look)\n"
              << "  --exposure <float>       Exposure in stops (overrides shot look)\n"
              << "  --warmth <float>         Blue to amber (-1 to 1)\n"
              << "  --tint <float>           Green to magenta (-1 to 1)\n"
              << "  --shadows <float>        Shadow gain in stops (-2 to 2)\n"
              << "  --highlights <float>     Highlight gain in stops (-3 to 3)\n"
              << "  --curve <low,mid,high>   Output brightness at 1/4, 1/2 and 3/4\n"
              << "  --shadow-tone <x,y>      Shadow colour on the unit disc (red at 1,0)\n"
              << "  --highlight-tone <x,y>   Highlight colour on the same disc\n"
              << "  --look-depth <float>     How soon dim light sinks towards black (overrides shot look)\n"
              << "  --color <float>          0 grey, 1 as the style shows it, more is stronger (overrides shot look)\n"
              << "  --white <float>          How many times display white is shown white (film only)\n"
              << "  --white-softness <float> Over how many stops it gets there (film only)\n"
              << "  --glow <float>           How much of what is brighter than white spreads (overrides shot look)\n"
              << "  --glow-spread <float>    From close (0) to wide (1) (overrides shot look)\n"
              << "  --background <r,g,b>     Where no light arrives, linear RGB 0-1 (overrides shot look)\n"
              << "  --opacity <float>        A fade to black, 0-1 (overrides shot look)\n"
              << "  --intensity <float>      Trace intensity multiplier (overrides shot trace)\n"
              << "  --sampling <method>      standard (default), weighted or ears (experimental)\n"
              << "                           For this render only. EARS fits a plan on this shot.\n"
              << "  --profile <times|counts> Print what the frame's time went to: tracing, depositing\n"
              << "                           into line space and gathering it. counts also counts\n"
              << "                           segments and deposits, which slows the deposits\n"
              << "  --hdr <path.pfm>         Also save the light before the look is applied, as a\n"
              << "                           float image (linear sRGB, per traced ray)\n"
              << "\nBuilt-in scenes: ";
    for (const auto& entry : get_builtin_scenes())
        std::cerr << entry.name << " ";
    std::cerr << "\n";
}

static Shot resolve_shot(const std::string& arg) {
    namespace fs = std::filesystem;

    // Try built-in name first
    if (auto s = find_builtin_scene(arg)) return *s;

    const fs::path candidate{arg};
    const bool looks_like_path = candidate.has_extension()
        || arg.find('/') != std::string::npos
        || arg.find('\\') != std::string::npos;
    if (looks_like_path || fs::exists(candidate)) {
        std::string error;
        if (auto s = try_load_shot_json(arg, &error)) return *s;
        if (!error.empty())
            std::cerr << error << "\n";
        std::exit(1);
    }

    std::cerr << "Unknown scene: " << arg << "\n";
    std::cerr << "Available: ";
    for (auto& entry : get_builtin_scenes())
        std::cerr << entry.name << " ";
    std::cerr << "\n";
    std::exit(1);
}

int main(int argc, char** argv) try {
    std::string scene_name = "three_spheres";
    std::string output = "output.png";
    std::string save_shot_path;
    std::string hdr_path;
    Profiling profiling = Profiling::Off;
    Sampling sampling = Sampling::Standard;
    bool fit_ears = false;
    int frame = 0;

    CliOverrides overrides;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc)
            scene_name = argv[++i];
        else if (std::strcmp(argv[i], "--output") == 0 && i + 1 < argc)
            output = argv[++i];
        else if (std::strcmp(argv[i], "--save-shot") == 0 && i + 1 < argc)
            save_shot_path = argv[++i];
        else if (std::strcmp(argv[i], "--width") == 0 && i + 1 < argc)
            overrides.width = integer(argv[++i]);
        else if (std::strcmp(argv[i], "--height") == 0 && i + 1 < argc)
            overrides.height = integer(argv[++i]);
        else if (std::strcmp(argv[i], "--rays") == 0 && i + 1 < argc)
            overrides.rays = integer<int64_t>(argv[++i]);
        else if (std::strcmp(argv[i], "--batch") == 0 && i + 1 < argc)
            overrides.batch = integer(argv[++i]);
        else if (std::strcmp(argv[i], "--depth") == 0 && i + 1 < argc)
            overrides.depth = integer(argv[++i]);
        else if (std::strcmp(argv[i], "--seed-mode") == 0 && i + 1 < argc) {
            const char* value = argv[++i];
            if (auto mode = parse_seed_mode(value)) overrides.seed_mode = *mode;
            else {
                std::cerr << "Invalid seed mode: " << value << "\n";
                return 1;
            }
        } else if (std::strcmp(argv[i], "--denoise") == 0) {
            overrides.denoise = true;
        } else if (std::strcmp(argv[i], "--no-denoise") == 0) {
            overrides.denoise = false;
        } else if (std::strcmp(argv[i], "--style") == 0 && i + 1 < argc) {
            const char* value = argv[++i];
            overrides.style = parse_film_style(value);
            if (!overrides.style) {
                std::cerr << "Invalid film style: " << value << "\n";
                return 1;
            }
        } else if (std::strcmp(argv[i], "--frame") == 0 && i + 1 < argc) {
            frame = integer(argv[++i]);
            if (frame < 0) {
                std::cerr << "Frame index must be >= 0\n";
                return 1;
            }
        } else if (const auto field = look_field(argv[i]); field && i + 1 < argc)
            overrides.look.emplace_back(field, numbers<1>(argv[++i])[0]);
        else if (std::strcmp(argv[i], "--curve") == 0 && i + 1 < argc)
            overrides.curve = numbers<3>(argv[++i]);
        else if (std::strcmp(argv[i], "--shadow-tone") == 0 && i + 1 < argc) {
            const auto [x, y] = numbers<2>(argv[++i]);
            overrides.shadow_tone = {x, y};
        } else if (std::strcmp(argv[i], "--highlight-tone") == 0 && i + 1 < argc) {
            const auto [x, y] = numbers<2>(argv[++i]);
            overrides.highlight_tone = {x, y};
        } else if (std::strcmp(argv[i], "--intensity") == 0 && i + 1 < argc)
            overrides.intensity = numbers<1>(argv[++i])[0];
        else if (std::strcmp(argv[i], "--background") == 0 && i + 1 < argc)
            overrides.background = numbers<3>(argv[++i], true); // a single value is grey
        else if (std::strcmp(argv[i], "--sampling") == 0 && i + 1 < argc) {
            std::string_view method = argv[++i];
            fit_ears = method == "ears";
            sampling = fit_ears ? Sampling::Weighted : parse_sampling(method);
        } else if (std::strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            const std::string mode = argv[++i];
            if (mode == "times") profiling = Profiling::Times;
            else if (mode == "counts") profiling = Profiling::Counts;
            else {
                std::cerr << "--profile is times or counts\n";
                return 1;
            }
        } else if (std::strcmp(argv[i], "--hdr") == 0 && i + 1 < argc) {
            hdr_path = argv[++i];
        } else if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            print_usage();
            return 0;
        } else {
            std::cerr << "Unknown option: " << argv[i] << "\n";
            print_usage();
            return 1;
        }
    }

    // Load shot and apply CLI overrides
    Shot shot = resolve_shot(scene_name);
    overrides.apply_to(shot);
    if (auto why = framing_fault(shot.camera, shot.canvas); !why.empty()) throw std::invalid_argument(why);
    if (auto why = trace_fault(shot.trace.to_trace_config(frame), shot.trace.rays); !why.empty())
        throw std::invalid_argument(why);
    if (const std::string fault = look_fault(shot.look); !fault.empty()) {
        std::cerr << "Invalid look: " << fault << "\n";
        return 1;
    }

    if (!save_shot_path.empty()) {
        ensure_scene_entity_ids(shot.scene);
        std::string error;
        if (!save_shot_json(shot, save_shot_path, &error)) {
            std::cerr << "Failed to save shot: " << error << "\n";
            return 1;
        }
        std::cerr << "Saved shot: " << save_shot_path << "\n";
        return 0;
    }

    // Render using RenderSession
    RenderSession session(shot.canvas.width, shot.canvas.height, profiling, sampling);
    if (fit_ears) {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        const auto plan = session.train_ears(shot);
        if (profiling != Profiling::Off) {
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            std::cerr << "EARS pilot " << plan.stats.pilot_rays << " rays in " << ms << " ms\n";
        }
    }
    auto result = session.render_shot(shot, frame);
    if (profiling != Profiling::Off) {
        const RenderProfile p = session.profile();
        std::cerr << "trace " << p.trace_ms << " ms, deposit " << p.deposit_ms << " ms, gather " << p.gather_ms
                  << " ms, line space " << p.bytes / (1024 * 1024) << " MB";
        if (profiling == Profiling::Counts) std::cerr << ", " << p.segments << " segments, " << p.deposits << " deposits";
        if (fit_ears && profiling == Profiling::Counts) std::cerr << ", " << p.extra_paths << " extra paths";
        std::cerr << "\n";
    }

    std::cerr << result.total_rays << " rays\n";

    std::string error;
    if (!hdr_path.empty()) {
        const std::vector<float> light = session.read_light();
        if (!export_pfm(hdr_path, light.data(), result.width, result.height, &error)) {
            std::cerr << "Failed to save: " << error << "\n";
            return 1;
        }
        std::cerr << "Saved: " << hdr_path << "\n";
    }

    if (export_png(output, result.pixels, result.width, result.height, SaveMode::Replace, &error)) {
        std::cerr << "Saved: " << output << "\n";
    } else {
        std::cerr << "Failed to save: " << error << "\n";
        return 1;
    }

    return 0;
} catch (const std::exception& error) {
    std::cerr << "lpt2d-cli: " << error.what() << "\n";
    return 1;
}
