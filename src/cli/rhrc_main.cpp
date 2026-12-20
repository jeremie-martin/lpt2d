// Runs the R-HRC grid solver on a raw float grid and times it.
//
//   lpt2d-rhrc --n 512 --in scene.f32 --out fluence.f32 [--repeats 20] [--float32]
//
// Both files are n * n RGBA float32, row-major. Input: rgb emission, a
// opacity. Output: rgb fluence.

#include "headless.h"
#include "rhrc.h"

#include <GL/glew.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    int n = 0, repeats = 20;
    bool float32 = false;
    std::string in_path, out_path;
    for (int i = 1; i < argc; i++) {
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (!std::strcmp(argv[i], "--n"))
            n = std::atoi(next());
        else if (!std::strcmp(argv[i], "--repeats"))
            repeats = std::atoi(next());
        else if (!std::strcmp(argv[i], "--in"))
            in_path = next();
        else if (!std::strcmp(argv[i], "--out"))
            out_path = next();
        else if (!std::strcmp(argv[i], "--float32"))
            float32 = true;
        else {
            std::cerr << "usage: lpt2d-rhrc --n N --in FILE [--out FILE] [--repeats R] [--float32]\n";
            return 2;
        }
    }
    if (n <= 0 || in_path.empty() || repeats < 1) {
        std::cerr << "lpt2d-rhrc: --n and --in are required\n";
        return 2;
    }

    const size_t count = static_cast<size_t>(n) * static_cast<size_t>(n) * 4;
    std::vector<float> grid(count);
    std::ifstream in(in_path, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(grid.data()), static_cast<std::streamsize>(count * sizeof(float)))) {
        std::cerr << "lpt2d-rhrc: " << in_path << " does not hold " << n << "x" << n << " RGBA float32\n";
        return 1;
    }

    HeadlessGL gl;
    if (!gl.init()) {
        std::cerr << "lpt2d-rhrc: failed to initialize EGL context\n";
        return 1;
    }
    glewExperimental = GL_TRUE;
    if (glewContextInit() != GLEW_OK) {
        std::cerr << "lpt2d-rhrc: failed to initialize GLEW\n";
        return 1;
    }

    RhrcSolver solver;
    if (!solver.init(n, float32))
        return 1;
    solver.upload(grid.data());
    solver.solve(); // warm up: shader compilation, first-touch allocation
    glFinish();
    if (GLenum err = glGetError(); err != GL_NO_ERROR) {
        std::cerr << "lpt2d-rhrc: GL error 0x" << std::hex << err << " during solve\n";
        return 1;
    }

    std::vector<double> ms;
    for (int r = 0; r < repeats; r++) {
        auto t0 = std::chrono::steady_clock::now();
        solver.solve();
        glFinish();
        ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    std::sort(ms.begin(), ms.end());

    std::cout << "renderer: " << glGetString(GL_RENDERER) << "\n"
              << "size: " << n << "\n"
              << "memory_mb: " << static_cast<double>(solver.bytes()) / (1024.0 * 1024.0) << "\n"
              << "median_ms: " << ms[ms.size() / 2] << "\n"
              << "min_ms: " << ms.front() << "\n";

    if (!out_path.empty()) {
        solver.read(grid.data());
        std::ofstream out(out_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(grid.data()), static_cast<std::streamsize>(count * sizeof(float)));
        if (!out) {
            std::cerr << "lpt2d-rhrc: cannot write " << out_path << "\n";
            return 1;
        }
    }
    return 0;
}
