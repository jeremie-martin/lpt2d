#include "export.h"
#include "color.h"
#include "scene.h"
#include "scenes.h"
#include "serialize.h"
#include "session.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

struct CliOverrides {
    std::optional<int> width, height;
    std::optional<int64_t> rays;
    std::optional<int> batch, depth;
    std::optional<float> intensity;
    std::optional<SeedMode> seed_mode;
    std::optional<float> exposure, light_depth, color, white, white_softness, glow, glow_spread, opacity;
    std::optional<std::array<float, 3>> background;

    void apply_to(Shot& shot) const {
        if (width) shot.canvas.width = *width;
        if (height) shot.canvas.height = *height;
        if (rays) shot.trace.rays = *rays;
        if (batch) shot.trace.batch = *batch;
        if (depth) shot.trace.depth = *depth;
        if (intensity) shot.trace.intensity = *intensity;
        if (seed_mode) shot.trace.seed_mode = *seed_mode;
        if (exposure) shot.look.exposure = *exposure;
        if (light_depth) shot.look.depth = *light_depth;
        if (color) shot.look.color = *color;
        if (white) shot.look.white = *white;
        if (white_softness) shot.look.white_softness = *white_softness;
        if (glow) shot.look.glow = *glow;
        if (glow_spread) shot.look.glow_spread = *glow_spread;
        if (opacity) shot.look.opacity = *opacity;
        if (background) std::copy(background->begin(), background->end(), shot.look.background);
    }
};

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
              << "  --frame <int>      Runtime frame index for decorrelated seed mode (default: 0)\n"
              << "  --exposure <float>       Exposure in stops (overrides shot look)\n"
              << "  --look-depth <float>     How soon dim light sinks towards black (overrides shot look)\n"
              << "  --color <float>          0 grey, 1 as the light is, more is stronger (overrides shot look)\n"
              << "  --white <float>          How many times display white is shown white (overrides shot look)\n"
              << "  --white-softness <float> Over how many stops it gets there (overrides shot look)\n"
              << "  --glow <float>           How much of what is brighter than white spreads (overrides shot look)\n"
              << "  --glow-spread <float>    From close (0) to wide (1) (overrides shot look)\n"
              << "  --background <r,g,b>     Where no light arrives, linear RGB 0-1 (overrides shot look)\n"
              << "  --opacity <float>        A fade to black, 0-1 (overrides shot look)\n"
              << "  --intensity <float>      Trace intensity multiplier (overrides shot trace)\n"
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

int main(int argc, char** argv) {
    std::string scene_name = "three_spheres";
    std::string output = "output.png";
    std::string save_shot_path;
    std::string hdr_path;
    Profiling profiling = Profiling::Off;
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
            overrides.width = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--height") == 0 && i + 1 < argc)
            overrides.height = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--rays") == 0 && i + 1 < argc)
            overrides.rays = std::strtoll(argv[++i], nullptr, 10);
        else if (std::strcmp(argv[i], "--batch") == 0 && i + 1 < argc)
            overrides.batch = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--depth") == 0 && i + 1 < argc)
            overrides.depth = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--seed-mode") == 0 && i + 1 < argc) {
            const char* value = argv[++i];
            if (auto mode = parse_seed_mode(value)) overrides.seed_mode = *mode;
            else {
                std::cerr << "Invalid seed mode: " << value << "\n";
                return 1;
            }
        } else if (std::strcmp(argv[i], "--frame") == 0 && i + 1 < argc) {
            frame = std::atoi(argv[++i]);
            if (frame < 0) {
                std::cerr << "Frame index must be >= 0\n";
                return 1;
            }
        }
        else if (std::strcmp(argv[i], "--exposure") == 0 && i + 1 < argc)
            overrides.exposure = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--look-depth") == 0 && i + 1 < argc)
            overrides.light_depth = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--color") == 0 && i + 1 < argc)
            overrides.color = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--white") == 0 && i + 1 < argc)
            overrides.white = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--white-softness") == 0 && i + 1 < argc)
            overrides.white_softness = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--glow") == 0 && i + 1 < argc)
            overrides.glow = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--glow-spread") == 0 && i + 1 < argc)
            overrides.glow_spread = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--opacity") == 0 && i + 1 < argc)
            overrides.opacity = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--intensity") == 0 && i + 1 < argc)
            overrides.intensity = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--background") == 0 && i + 1 < argc) {
            char* end = nullptr;
            float r = std::strtof(argv[++i], &end);
            float g = r, b = r;
            if (end && *end == ',') { g = std::strtof(end + 1, &end); }
            if (end && *end == ',') { b = std::strtof(end + 1, &end); }
            overrides.background = {r, g, b};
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
    RenderSession session(shot.canvas.width, shot.canvas.height, profiling);
    auto result = session.render_shot(shot, frame);
    if (profiling != Profiling::Off) {
        const RenderProfile p = session.profile();
        std::cerr << "trace " << p.trace_ms << " ms, deposit " << p.deposit_ms << " ms, gather " << p.gather_ms
                  << " ms, line space " << p.bytes / (1024 * 1024) << " MB";
        if (profiling == Profiling::Counts) std::cerr << ", " << p.segments << " segments, " << p.deposits << " deposits";
        std::cerr << "\n";
    }

    std::cerr << shot.trace.rays << "/" << shot.trace.rays << " rays\n";

    if (!hdr_path.empty()) {
        // Portable float map: rows bottom-up, little-endian.
        const std::vector<float> light = session.read_light();
        std::ofstream out(hdr_path, std::ios::binary);
        out << "PF\n" << result.width << " " << result.height << "\n-1.0\n";
        const size_t row = (size_t)result.width * 3 * sizeof(float);
        for (int y = result.height - 1; y >= 0; --y)
            out.write(reinterpret_cast<const char*>(light.data()) + (size_t)y * row, (std::streamsize)row);
        if (!out) {
            std::cerr << "Failed to save: " << hdr_path << "\n";
            return 1;
        }
        std::cerr << "Saved: " << hdr_path << "\n";
    }

    if (export_png(output, result.pixels.data(), result.width, result.height)) {
        std::cerr << "Saved: " << output << "\n";
    } else {
        std::cerr << "Failed to save: " << output << "\n";
        return 1;
    }

    return 0;
}
