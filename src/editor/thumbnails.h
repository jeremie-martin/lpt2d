#pragma once

#include "renderer.h"
#include "staged_file.h"

#include <filesystem>
#include <list>
#include <string>

// Only the visible tiles request images. A miss schedules at most one small render
// after the window has been drawn, shared by the browser and the version strip.
class Thumbnails {
public:
    explicit Thumbnails(Sampling sampling = Sampling::Standard) : renderer_(sampling) {}

    struct Tile {
        std::filesystem::path path;
        std::optional<FileStamp> stamp;
        unsigned texture = 0;
        int width = 0, height = 0;
        std::string error;
        Tile() = default;
        Tile(const Tile&) = delete;
        Tile& operator=(const Tile&) = delete;
        ~Tile();
    };

    const Tile* find(const std::filesystem::path& path);
    bool render_one();
    void cancel() { pending_.clear(); }

private:
    std::list<Tile> cache_; // most recently seen first
    std::filesystem::path pending_;
    Renderer renderer_;
};
