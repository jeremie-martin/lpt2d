#include "app.h"

#include "renderer.h"
#include "scenes.h"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>
#include <string>

int main(int argc, char** argv) try {
    AppConfig config;
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strcmp(arg, "--scene") == 0 && i + 1 < argc) {
            config.scene = argv[++i];
        } else if (std::strcmp(arg, "--width") == 0 && i + 1 < argc) {
            config.width = std::atoi(argv[++i]);
        } else if (std::strcmp(arg, "--height") == 0 && i + 1 < argc) {
            config.height = std::atoi(argv[++i]);
        } else if (std::strcmp(arg, "--sampling") == 0 && i + 1 < argc) {
            config.sampling = parse_sampling(argv[++i]);
        } else if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0) {
            std::cout << "Usage: lpt2d [shot] [--scene <shot>] [--width <pixels>] [--height <pixels>] [--sampling <method>]\n\n"
                      << "<shot> is a shot file (JSON) or a built-in shot:";
            for (const BuiltinScene& entry : get_builtin_scenes()) std::cout << " " << entry.name;
            std::cout << "\n--width and --height size the window.\n"
                      << "--sampling selects standard (default) or weighted for preview and export.\n";
            return 0;
        } else if (arg[0] != '-' && config.scene.empty()) {
            config.scene = arg;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            return 1;
        }
    }
    return run_app(config);
} catch (const std::exception& e) {
    std::cerr << "lpt2d: " << e.what() << "\n";
    return 1;
}
