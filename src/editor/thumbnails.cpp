#include "thumbnails.h"

#include "objects.h"
#include "scene.h"
#include "serialize.h"
#include "session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <utility>

Thumbnails::Tile::~Tile() {
    if (texture) glDeleteTextures(1, &texture);
}

const Thumbnails::Tile* Thumbnails::find(const std::filesystem::path& path) {
    std::error_code ec;
    for (auto it = cache_.begin(); it != cache_.end(); ++it) {
        if (it->path != path) continue;
        if (it->modified != std::filesystem::last_write_time(path, ec)) {
            cache_.erase(it);
            break;
        }
        cache_.splice(cache_.begin(), cache_, it);
        return &cache_.front();
    }
    if (pending_.empty()) pending_ = path;
    return nullptr;
}

bool Thumbnails::render_one() {
    if (pending_.empty()) return false;
    if (cache_.size() == 96) cache_.pop_back();
    Tile& tile = cache_.emplace_front();
    tile.path = std::exchange(pending_, {});
    std::error_code ec;
    tile.modified = std::filesystem::last_write_time(tile.path, ec);
    try {
        auto shot = try_load_shot_json(tile.path.string(), &tile.error);
        if (!shot) return true;
        const Canvas& canvas = shot->canvas;
        if (canvas.width <= 0 || canvas.height <= 0 || shot->trace.depth < 1 || shot->trace.depth > 64)
            throw std::runtime_error("Cannot preview this canvas or trace depth");

        // Keep the trace buffer small, even for a deep shot. Use a separate renderer so
        // the preview keeps all its rays and its held image.
        if (!renderer_.width()) {
            if (!renderer_.init()) throw std::runtime_error("Cannot initialise thumbnails");
            renderer_.set_clip_to_view(true);
        }
        const double scale = 224.0 / std::max(canvas.width, canvas.height);
        tile.width = std::max(1, (int)std::round(canvas.width * scale));
        tile.height = std::max(1, (int)std::round(canvas.height * scale));
        renderer_.resize(tile.width, tile.height);
        const Bounds bounds = camera_bounds(*shot);
        renderer_.upload_scene(shot->scene, bounds);
        renderer_.upload_fills(shot->scene, bounds, shot->trace.intensity);
        renderer_.clear();
        if (renderer_.num_lights()) {
            TraceConfig trace = shot->trace.to_trace_config(0);
            const int limit = 600'000 / (trace.depth * renderer_.records_per_piece());
            trace.batch_size = (int)std::clamp<int64_t>(shot->trace.rays, 1, std::min(40'000, limit));
            // Without grain where the GPU is fast enough, and soon there where it is not.
            using Clock = std::chrono::steady_clock;
            const auto enough = Clock::now() + std::chrono::milliseconds(80);
            FrameTrace frame(renderer_, trace, std::min<int64_t>(shot->trace.rays, 1'000'000));
            do frame.step();
            while (!frame.done() && Clock::now() < enough);
        }
        renderer_.update_display(shot->look);
        glGenTextures(1, &tile.texture);
        glBindTexture(GL_TEXTURE_2D, tile.texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGB8, tile.width, tile.height);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glCopyImageSubData(renderer_.display_texture(), GL_TEXTURE_2D, 0, 0, 0, 0, tile.texture, GL_TEXTURE_2D, 0, 0, 0, 0,
                           tile.width, tile.height, 1);
        glBindTexture(GL_TEXTURE_2D, 0);
    } catch (const std::exception& e) {
        tile.error = e.what();
    }
    return true;
}
