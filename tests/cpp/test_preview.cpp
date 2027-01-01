// The GUI's preview against the headless path: what the window shows is the
// frame RenderSession renders.

#include "test_harness.h"

#include "headless.h"
#include "objects.h"
#include "picture.h"
#include "preview.h"
#include "scene_ops.h"
#include "scenes.h"
#include "session.h"
#include "serialize.h"
#include "thumbnails.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>

namespace {

Shot small_shot(const char* name, int64_t rays) {
    Shot shot = *find_builtin_scene(name);
    shot.canvas = {480, 270};
    shot.trace.rays = rays;
    shot.trace.denoise = false;
    return shot;
}

double psnr(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); ++i) sum += ((double)a[i] - b[i]) * ((double)a[i] - b[i]);
    const double mse = sum / (double)a.size();
    return mse > 0.0 ? 10.0 * std::log10(255.0 * 255.0 / mse) : 200.0;
}

// The preview lives in a context of its own, like the window's; sessions bring theirs.
struct PreviewContext {
    HeadlessGL gl;
    std::optional<Preview> preview;

    explicit PreviewContext(Sampling sampling = Sampling::Standard) {
        if (gl.init()) preview.emplace(sampling);
    }
    ~PreviewContext() {
        if (preview) {
            gl.make_current();
            preview.reset();
        }
    }
    void use() { gl.make_current(); }

    std::vector<uint8_t> final_frame(const Shot& shot) {
        use();
        preview->render_final(shot, 0);
        while (preview->rendering_final()) preview->update(shot, shot.scene, 0);
        return preview->take_final();
    }
};

std::vector<uint8_t> pixels(unsigned texture, int w, int h) {
    std::vector<uint8_t> rgb((size_t)w * h * 3);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
    return rgb;
}

} // namespace

TEST(reference_traces_the_other_frame_at_preview_size_and_keeps_both_images) {
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    Shot other = small_shot("prism", 2'000'000);
    ctx.final_frame(other);
    const auto expected = pixels(ctx.preview->texture(), 480, 270);
    const Shot current = small_shot("diamond", 200'000);
    ctx.preview->update(current, current.scene, 0);
    const auto before = pixels(ctx.preview->texture(), 480, 270);
    const int64_t rays = ctx.preview->rays();

    other.canvas = {1920, 1080};
    Reference reference(Sampling::Standard);
    reference.select(other);
    reference.step(current.canvas, 0);
    REQUIRE_TRUE(reference.progress() > 0 && reference.progress() < 1);
    while (!reference.complete()) reference.step(current.canvas, 0);
    const auto saved = reference.texture();
    glBindTexture(GL_TEXTURE_2D, saved);
    GLint width = 0, height = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
    REQUIRE_TRUE(width == 480 && height == 270);
    const auto finished = pixels(saved, width, height);
    ASSERT_TRUE(expected == finished);
    ASSERT_EQ(ctx.preview->rays(), rays);
    ASSERT_EQ(pixels(ctx.preview->texture(), 480, 270), before);

    ctx.preview->update(current, current.scene, 0);
    ASSERT_TRUE(ctx.preview->rays() > rays);
    reference.select(other);
    reference.step(current.canvas, 0);
    ASSERT_TRUE(reference.complete());
    ASSERT_EQ(reference.texture(), saved);
    ASSERT_EQ(pixels(saved, width, height), finished);
    other.look.exposure -= 3;
    reference.select(other);
    ASSERT_FALSE(reference.complete());
    while (!reference.complete()) reference.step(current.canvas, 0);
    ASSERT_TRUE(psnr(expected, pixels(reference.texture(), width, height)) < 30.0);
}

TEST(progressive_refreshes_do_not_change_the_finished_image) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    Shot shot = small_shot("prism", 123'457);
    shot.canvas = {160, 90};
    for (Sampling sampling : {Sampling::Standard, Sampling::Weighted}) {
        Renderer r(sampling);
        REQUIRE_TRUE(r.init());
        r.resize(160, 90);
        r.upload_scene(shot.scene, camera_bounds(shot));
        auto draw = [&](int steps) {
            r.clear();
            std::vector<float> light;
            for (int i = 1; i <= steps; ++i) {
                r.trace_and_draw(shot.trace.to_trace_config(0), shot.trace.rays * i / steps - r.total_rays());
                r.read_light(light);
            }
            REQUIRE_TRUE(r.settle());
            std::vector<float> final;
            r.read_light(final);
            ASSERT_TRUE(final == light);
            return final;
        };
        ASSERT_TRUE(draw(1) == draw(7));
    }
}

TEST(refreshes_across_a_full_run_preserve_the_committed_light) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    Shot shot;
    shot.canvas = {32, 18};
    shot.scene.lights.emplace_back(PointLight{});
    shot.trace.depth = 1;
    Renderer r;
    REQUIRE_TRUE(r.init());
    r.resize(32, 18);
    r.upload_scene(shot.scene, camera_bounds(shot));
    const auto draw = [&](int64_t step, bool refresh) {
        r.clear();
        std::vector<float> preview;
        const auto limit = std::min(step, r.most_rays(1));
        for (int64_t left = 16'300'001; left > 0; left -= limit) {
            r.trace_and_draw(shot.trace.to_trace_config(0), std::min(left, limit));
            if (refresh) r.read_light(preview);
        }
        REQUIRE_TRUE(r.settle());
        std::vector<float> result;
        r.read_light(result);
        if (refresh) ASSERT_TRUE(preview == result);
        return result;
    };
    const auto expected = draw(2'000'000, false);
    ASSERT_TRUE(std::ranges::max(expected) > 0.0f);
    ASSERT_TRUE(expected == draw(1'150'000, true));
}

TEST(browsing_is_lazy_and_keeps_the_preview_intact) {
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() / "lpt2d_test_thumbnail.json";
    const fs::path bad = fs::temp_directory_path() / "lpt2d_test_broken.json";
    std::ofstream(bad) << "{}";
    Shot shot = small_shot("prism", 500'000);
    REQUIRE_TRUE(save_shot_json(shot, path));

    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    Preview& preview = *ctx.preview;
    preview.update(shot, shot.scene, 0);
    const int64_t rays = preview.rays();
    const auto before = pixels(preview.texture(), 480, 270);
    Thumbnails tiles;
    ASSERT_FALSE(tiles.render_one());
    ASSERT_FALSE(tiles.find(path));
    tiles.cancel(); // the browser was closed before the render
    ASSERT_FALSE(tiles.render_one());
    ASSERT_FALSE(tiles.find(path));
    ASSERT_FALSE(tiles.find(bad));
    REQUIRE_TRUE(tiles.render_one());
    ASSERT_FALSE(tiles.render_one()); // only one request per pass
    const auto* first = tiles.find(path);
    REQUIRE_TRUE(first && first->texture);
    ASSERT_EQ(first->width * 9, first->height * 16);
    const auto original = pixels(first->texture, first->width, first->height);
    ASSERT_FALSE(tiles.render_one()); // a hit costs no render
    ASSERT_FALSE(tiles.find(bad));
    REQUIRE_TRUE(tiles.render_one());
    const auto* broken = tiles.find(bad);
    REQUIRE_TRUE(broken && !broken->texture && !broken->error.empty());

    // Replace the same file on disk. The new look must show up on the same tile.
    const auto previous_time = fs::last_write_time(path);
    shot.look.exposure -= 4;
    REQUIRE_TRUE(save_shot_json(shot, path));
    fs::last_write_time(path, previous_time); // a replacement can preserve the timestamp
    ASSERT_FALSE(tiles.find(path));
    REQUIRE_TRUE(tiles.render_one());
    const auto* second = tiles.find(path);
    REQUIRE_TRUE(second && second->texture);
    const auto darker = pixels(second->texture, second->width, second->height);
    ASSERT_TRUE(std::accumulate(darker.begin(), darker.end(), 0) < std::accumulate(original.begin(), original.end(), 0));
    ASSERT_EQ(preview.rays(), rays);
    ASSERT_EQ(pixels(preview.texture(), 480, 270), before);

    const Shot next = small_shot("diamond", 20'000);
    preview.update(next, next.scene, 0);
    ASSERT_TRUE(pixels(preview.texture(), 480, 270) != before);
    fs::remove(path);
    fs::remove(bad);
}

TEST(preview_final_frame_is_the_headless_frame_bit_for_bit) {
    struct Case { const char* name; Sampling sampling; bool denoise; };
    for (const auto& [name, sampling, denoise] : {Case{"prism", Sampling::Standard, false},
                                                  Case{"three_spheres", Sampling::Standard, false},
                                                  Case{"prism", Sampling::Weighted, false},
                                                  Case{"prism", Sampling::Standard, true},
                                                  Case{"prism", Sampling::Weighted, true}}) {
        Shot shot = small_shot(name, 700'000);
        shot.trace.denoise = denoise;
        shot.trace.batch = 150'000; // four full batches and a tail
        RenderSession session(shot.canvas.width, shot.canvas.height, Profiling::Off, sampling);
        const RenderResult headless = session.render_shot(shot);

        PreviewContext ctx(sampling);
        REQUIRE_TRUE(ctx.preview.has_value());
        ctx.use();
        // The preview is part way through a frame of its own when the final one is asked for.
        ctx.preview->update(shot, shot.scene, 0, {.divisor = 2});
        const std::vector<uint8_t> final = ctx.final_frame(shot);
        ASSERT_EQ(final.size(), headless.pixels.size());
        ASSERT_TRUE(final == headless.pixels);
        ASSERT_TRUE(ctx.preview->complete());
        ASSERT_EQ(ctx.preview->rays(), headless.total_rays);
    }
}

TEST(preview_progressive_frame_matches_the_headless_frame) {
    constexpr int budget = 2'000'000;
    Shot shot = small_shot("prism", budget);
    RenderSession session(shot.canvas.width, shot.canvas.height);
    const RenderResult headless = session.render_shot(shot);

    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    // Force several refreshes independently of how many rays this GPU
    // can finish in a step. Raising the target must keep previous rays.
    int64_t previous = 0;
    for (int target : {12'345, 90'001, 511'003, budget}) {
        shot.trace.rays = target;
        ctx.preview->update(shot, shot.scene, 0, {.paused = true});
        REQUIRE_TRUE(ctx.preview->rays() == previous);
        while (!ctx.preview->complete()) {
            ctx.preview->update(shot, shot.scene, 0);
            REQUIRE_TRUE(ctx.preview->rays() > previous);
            previous = ctx.preview->rays();
        }
        ASSERT_EQ(previous, target);
    }
    // Stepping on does nothing more: the frame has its rays.
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->rays(), shot.trace.rays);

    ASSERT_TRUE(ctx.preview->pixels() == headless.pixels);
}

TEST(preview_refuses_a_canvas_the_gpu_cannot_hold_and_goes_on) {
    Shot shot = small_shot("prism", 50'000);
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    const std::vector<uint8_t> before = ctx.final_frame(shot);

    Shot huge = shot;
    huge.canvas.width = huge.canvas.height = 30000; // over a hundred gigabytes of line space
    for (int attempt = 0; attempt < 2; ++attempt) { // refused each time it is asked
        bool refused = false;
        try {
            ctx.preview->update(huge, huge.scene, 0, {.coarse_while_changing = false});
        } catch (const std::runtime_error& e) {
            refused = std::string(e.what()).find("cannot hold an image of 30000 x 30000") != std::string::npos;
        }
        ASSERT_TRUE(refused);
        ASSERT_TRUE(ctx.preview->ready());
    }
    bool export_refused = false;
    try {
        ctx.preview->render_final(huge, 0);
    } catch (const std::runtime_error&) {
        export_refused = true;
    }
    ASSERT_TRUE(export_refused);
    ASSERT_TRUE(!ctx.preview->rendering_final());

    // The shot it can hold is rendered as before.
    ASSERT_TRUE(ctx.final_frame(shot) == before);
}

TEST(preview_restarts_for_the_scene_but_not_for_the_look) {
    Shot shot = small_shot("prism", 50'000'000);
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    const PreviewOptions paused{.paused = true, .coarse_while_changing = false};
    for (int i = 0; i < 4; ++i) ctx.preview->update(shot, shot.scene, 0);
    const int64_t traced = ctx.preview->rays();
    ASSERT_TRUE(traced > 0);

    shot.look.exposure += 1.0f;
    shot.look.glow = 0.5f;
    ctx.preview->update(shot, shot.scene, 0, paused); // so that only a restart could change the count
    ASSERT_EQ(ctx.preview->rays(), traced);

    shot.trace.rays *= 2; // more rays: the frame goes on
    ctx.preview->update(shot, shot.scene, 0, paused);
    ASSERT_EQ(ctx.preview->rays(), traced);

    Visibility visibility;
    visibility.toggle(light_id(shot.scene.lights.empty() ? shot.scene.groups[0].lights[0] : shot.scene.lights[0]));
    ctx.preview->update(shot, visible_scene(shot.scene, visibility), 0, paused);
    ASSERT_EQ(ctx.preview->rays(), (int64_t)0);

    ctx.preview->update(shot, shot.scene, 0, {.divisor = 2, .coarse_while_changing = false}); // half size
    ASSERT_EQ(ctx.preview->width(), 240);
    ASSERT_TRUE(ctx.preview->rays() > 0);
    const Bounds frame = frame_bounds(shot);
    ASSERT_NEAR(ctx.preview->image_bounds().min.x, frame.min.x, 1e-6f);
}

TEST(preview_is_coarse_while_the_shot_keeps_changing_and_full_size_after) {
    // Above the drag threshold, within a 128 MiB storage block per orientation.
    Shot shot = *find_builtin_scene("prism");
    shot.canvas = {1280, 720};
    shot.trace.rays = 50'000'000;
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->width(), shot.canvas.width);
    for (int i = 0; i < 3; ++i) { // a drag: the scene differs at every update
        std::get<PointLight>(shot.scene.lights[0]).position.y += 0.01f;
        ctx.preview->update(shot, shot.scene, 0);
    }
    ASSERT_EQ(ctx.preview->width(), shot.canvas.width / 2);
    ASSERT_EQ(ctx.preview->requested_size(), shot.canvas); // no new reference render during a drag
    ASSERT_FALSE(ctx.preview->complete());
    // Same frame as the full-size one, seen through fewer pixels.
    const Bounds frame = frame_bounds(shot);
    ASSERT_NEAR(ctx.preview->image_bounds().max.x, frame.max.x, 1e-6f);

    std::this_thread::sleep_for(std::chrono::milliseconds(450)); // the drag has stopped
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->width(), shot.canvas.width);
    const int64_t traced = ctx.preview->rays();
    ASSERT_TRUE(traced > 0);
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_TRUE(ctx.preview->rays() > traced); // and it goes on from there
}

// A scene without light traces no ray and may keep its look: only its image says that it changed.
TEST(statistics_are_of_the_image_as_shown) {
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    Shot shot;
    shot.canvas = {64, 48};
    shot.camera.bounds = Bounds{{-4.0f / 3.0f, -1.0f}, {4.0f / 3.0f, 1.0f}};
    shot.scene.materials["bright"] = mat_diffuse(0.5f);
    shot.scene.materials["bright"].fill = 1.0f;
    shot.scene.shapes.push_back(Circle{"disc", {0.0f, 0.0f}, 0.2f, "bright"});
    const auto mean = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300)); // they follow a few times a second
        return ctx.preview->measures().tone.value().mean;
    };
    ctx.preview->update(shot, shot.scene, 0);
    const double small = mean();
    ASSERT_EQ(ctx.preview->measures().height, 48);
    std::get<Circle>(shot.scene.shapes[0]).radius = 0.9f;
    ctx.preview->update(shot, shot.scene, 0);
    const double large = mean();
    ASSERT_TRUE(small > 0.0 && large > 3.0 * small);
    // The renderer is used for something else meanwhile: what is shown stays, and so does its measure.
    shot.scene.lights.push_back(PointLight{});
    ctx.preview->light_shares(shot, 0);
    ASSERT_EQ(mean(), large);
}

// A picture whose lightness and hues are known: a quarter burnt, a quarter blue, half black.
TEST(the_picture_panel_tells_burnt_black_and_blue) {
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    Shot shot;
    shot.canvas = {64, 64};
    shot.look.exposure = 0.0f;
    shot.camera.bounds = Bounds{{-1.0f, -1.0f}, {1.0f, 1.0f}};
    const auto quarter = [&](const char* id, Vec3 color, float fill, float x, float y) {
        shot.scene.materials[id] = mat_diffuse(0.5f);
        shot.scene.materials[id].color = color;
        shot.scene.materials[id].fill = fill;
        Path p;
        p.id = id;
        p.closed = true;
        p.vertices = {{{x, y}}, {{x + 1.0f, y}}, {{x + 1.0f, y + 1.0f}}, {{x, y + 1.0f}}};
        p.material_id = id;
        shot.scene.shapes.push_back(p);
    };
    quarter("core", {1.0f, 1.0f, 1.0f}, 1000.0f, -1.0f, -1.0f);
    quarter("sea", {0.0f, 0.0f, 1.0f}, 0.5f, 0.0f, 0.0f);
    ctx.preview->update(shot, shot.scene, 0);
    const Measures& m = ctx.preview->measures(false);
    REQUIRE_TRUE(m.tone && m.color);
    ASSERT_FALSE(m.edges.has_value()); // the slow ones are not made for it
    ASSERT_NEAR((float)burnt(*m.tone), 0.25f, 1e-6f);
    ASSERT_NEAR((float)m.tone->dark, 0.5f, 1e-6f);
    ASSERT_EQ(std::string(main_hue(*m.color).name), std::string("blue"));
    ASSERT_TRUE(main_hue(*m.color).share > 0.99);
    ASSERT_TRUE(ctx.preview->measures(true).edges.has_value()); // and are when the statistics open, at once
}

// The exposure the Look panel suggests: what is brighter than 99% of the image comes out nearly
// white, whatever the lamps' strength, and from a small image early in the frame too.
TEST(suggested_exposure_follows_the_light) {
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    ASSERT_FALSE(ctx.preview->suggested_exposure().has_value()); // nothing has been rendered
    Shot shot = small_shot("prism", 600'000);
    const auto suggested = [&](const PreviewOptions& options) {
        while (!ctx.preview->complete()) ctx.preview->update(shot, shot.scene, 0, options);
        return ctx.preview->suggested_exposure();
    };
    const auto exposure = suggested({});
    REQUIRE_TRUE(exposure.has_value());
    shot.look.exposure = *exposure;
    ctx.preview->update(shot, shot.scene, 0);
    const float p99 = (float)ctx.preview->measures().tone.value().p99;
    std::printf("    suggested %.1f stops: the 99th percentile is shown at L* %.1f\n", *exposure, p99);
    ASSERT_TRUE(p99 > 82.0f && p99 < 97.0f);

    shot.trace.intensity *= 4.0f; // two stops more light
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_NEAR(suggested({}).value_or(0.0f), *exposure - 2.0f, 0.11f);
    shot.trace.intensity /= 4.0f;
    shot.trace.rays = 150'000;
    ctx.preview->update(shot, shot.scene, 0, {.divisor = 2});
    ASSERT_NEAR(suggested({.divisor = 2}).value_or(0.0f), *exposure, 0.21f);

    shot.scene.lights.clear();
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_FALSE(ctx.preview->suggested_exposure().has_value());
}

namespace {

// A free view in which `shot`'s frame is the block of the canvas's size whose top left pixel is (left, top).
FreeView view_around(const Shot& shot, int width, int height, int left, int top) {
    const Bounds frame = frame_bounds(shot);
    const float pixel = (frame.max.x - frame.min.x) / (float)shot.canvas.width;
    const Vec2 corner{frame.min.x - (float)left * pixel, frame.max.y + (float)top * pixel}; // the view's top left
    return {{{corner.x, corner.y - (float)height * pixel}, {corner.x + (float)width * pixel, corner.y}}, width, height};
}

std::vector<uint8_t> block(const std::vector<uint8_t>& pixels, int width, int left, int top, int block_width, int block_height) {
    std::vector<uint8_t> out;
    for (int y = 0; y < block_height; ++y) {
        const auto row = pixels.begin() + 3 * ((size_t)(top + y) * width + left);
        out.insert(out.end(), row, row + 3 * block_width);
    }
    return out;
}

} // namespace

// The free camera: the same light and the same look, on the frame, from wherever it is seen. A glow
// is as large on the scene as it is in the frame, whatever the view's own size.
TEST(a_free_view_shows_inside_the_frame_what_the_frame_shows) {
    Shot shot = small_shot("prism", 1'500'000);
    // The walls stand on the frame; as splitters they let some light out of it.
    REQUIRE_TRUE(shot.scene.materials.count("wall_mirror") == 1);
    shot.scene.materials["wall_mirror"] = mat_splitter(0.95f);
    // The lamp in the middle of the frame, so that its glow is all in it.
    std::get<PointLight>(shot.scene.lights[0]).position = {-0.8f, 0.0f};
    shot.look.exposure = -0.5f;
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    const auto finish = [&](const std::optional<FreeView>& view) {
        do ctx.preview->update(shot, shot.scene, 0, {.coarse_while_changing = false}, view);
        while (!ctx.preview->complete());
        return ctx.preview->pixels();
    };
    for (const float glow : {0.0f, 5.0f}) {
        shot.look.glow = glow;
        shot.look.glow_spread = 0.0f;
        const std::vector<uint8_t> frame = finish({});
        ASSERT_FALSE(ctx.preview->free());

        const FreeView view = view_around(shot, 800, 450, 250, 40);
        const std::vector<uint8_t> seen = finish(view);
        ASSERT_TRUE(ctx.preview->free());
        ASSERT_EQ(ctx.preview->width(), 800);
        ASSERT_NEAR(ctx.preview->image_bounds().min.x, view.bounds.min.x, 1e-6f);
        ASSERT_EQ(seen.size(), (size_t)800 * 450 * 3);
        const double inside = psnr(block(seen, 800, 250, 40, 480, 270), frame);
        const double beside = psnr(block(seen, 800, 240, 40, 480, 270), frame);
        std::printf("    free view against the frame (glow %.0f): %.1f dB inside it, %.1f dB ten pixels beside it\n",
                    glow, inside, beside);
        ASSERT_TRUE(inside > 40.0);
        ASSERT_TRUE(beside < 30.0);
        // And the view has light where the frame has none to show: beyond its edge.
        const std::vector<uint8_t> outside = block(seen, 800, 0, 300, 240, 150);
        ASSERT_TRUE(*std::max_element(outside.begin(), outside.end()) > 0);
    }
}

TEST(a_free_view_keeps_its_light_while_the_frame_is_moved) {
    Shot shot = small_shot("prism", 50'000'000);
    shot.look.glow = 1.0f;
    shot.look.exposure = 0.0f;
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    const FreeView view = view_around(shot, 640, 360, 80, 45);
    const PreviewOptions paused{.paused = true, .coarse_while_changing = false};
    for (int i = 0; i < 3; ++i) ctx.preview->update(shot, shot.scene, 0, {}, view);
    const int64_t traced = ctx.preview->rays();
    ASSERT_TRUE(traced > 0);
    const std::vector<uint8_t> before = ctx.preview->pixels();

    // The frame says how large the glow is, not what is traced.
    const Bounds frame = frame_bounds(shot);
    shot.camera = {};
    shot.camera.bounds = Bounds{frame.min * 3.0f, frame.max * 3.0f};
    ctx.preview->update(shot, shot.scene, 0, paused, view);
    ASSERT_EQ(ctx.preview->rays(), traced);
    ASSERT_TRUE(psnr(ctx.preview->pixels(), before) < 45.0); // the glow grew with it

    FreeView panned = view; // but looking elsewhere starts again
    panned.bounds.min.x += 0.1f;
    panned.bounds.max.x += 0.1f;
    ctx.preview->update(shot, shot.scene, 0, paused, panned);
    ASSERT_EQ(ctx.preview->rays(), (int64_t)0);
    ctx.preview->update(shot, shot.scene, 0, paused); // and so does returning to the frame
    ASSERT_FALSE(ctx.preview->free());
    ASSERT_EQ(ctx.preview->width(), 480);

    // A window has any size: line space takes a raster that is no canvas's.
    const FreeView odd = view_around(shot, 1157, 753, 300, 200);
    ctx.preview->update(shot, shot.scene, 0, {.coarse_while_changing = false}, odd);
    ASSERT_EQ(ctx.preview->width(), odd.width);
    ASSERT_EQ(ctx.preview->height(), odd.height);
    ASSERT_TRUE(ctx.preview->rays() > 0);
    ASSERT_FALSE(ctx.preview->reduced());
    ctx.preview->update(shot, shot.scene, 0, {.divisor = 2, .coarse_while_changing = false}, odd);
    ASSERT_EQ(ctx.preview->width(), odd.width / 2);
    ASSERT_TRUE(ctx.preview->reduced());
}

// Light adds up: two lights that differ only in intensity share the frame in proportion.
TEST(light_shares_follow_the_sources_intensities) {
    Shot shot;
    shot.canvas = {480, 270};
    shot.camera.bounds = Bounds{{-1.6f, -0.9f}, {1.6f, 0.9f}};
    shot.trace.rays = 2'000'000;
    PointLight weak, strong;
    weak.id = "weak";
    weak.position = {-0.5f, 0.0f}; // mirror images of each other in the frame
    weak.intensity = 1.0f;
    strong.id = "strong";
    strong.position = {0.5f, 0.0f};
    strong.intensity = 3.0f;
    shot.scene.lights = {weak, strong};

    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    ctx.preview->update(shot, shot.scene, 0);
    const std::vector<LightShare> shares = ctx.preview->light_shares(shot, 0);
    ASSERT_EQ(shares.size(), (size_t)2);
    ASSERT_TRUE(shares[0].source.light.id == "strong");
    ASSERT_NEAR(shares[0].share, 0.75f, 0.01f);
    ASSERT_NEAR(shares[1].share, 0.25f, 0.01f);

    // The renderer was borrowed: the frame starts again and is the frame.
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->width(), 480);
    ASSERT_TRUE(ctx.preview->rays() > 0 && ctx.preview->rays() < 400'000);

    // A light that points away from the frame gives it nothing; a surface that shines gives the rest.
    shot.scene.materials["lamp"] = mat_absorber();
    shot.scene.materials["lamp"].emission = 1.0f;
    shot.scene.shapes.push_back(Segment{"glow", {-0.5f, 0.5f}, {0.5f, 0.5f}, "lamp"});
    ProjectorLight away;
    away.id = "away";
    away.position = {5.0f, 0.0f};
    away.direction = {1.0f, 0.0f};
    away.spread = 0.1f;
    shot.scene.lights.push_back(away);
    const std::vector<LightShare> with_surface = ctx.preview->light_shares(shot, 0);
    ASSERT_EQ(with_surface.size(), (size_t)4);
    float total = 0.0f, surface = -1.0f, pointing_away = -1.0f;
    for (const LightShare& s : with_surface) {
        total += s.share;
        if (s.source.kind == Source::Surface) surface = s.share;
        if (s.source.light.id == "away") pointing_away = s.share;
    }
    ASSERT_NEAR(total, 1.0f, 1e-4f);
    ASSERT_TRUE(surface > 0.02f);
    ASSERT_NEAR(pointing_away, 0.0f, 1e-6f);

    // Under a sky, each lamp's share is of more light; the sky's own is what it alone gives: 0.5 everywhere it is seen.
    shot.scene.sky.intensity = 0.5f;
    const std::vector<LightShare> under_sky = ctx.preview->light_shares(shot, 0);
    ASSERT_EQ(under_sky.size(), (size_t)5);
    float sky = 0.0f, dimmed = 0.0f, all = 0.0f;
    for (const LightShare& s : under_sky) {
        all += s.share;
        if (s.source.kind == Source::Sky) sky = s.share;
        if (s.source.kind == Source::Surface) dimmed = s.share;
        if (s.source.light.id == "away") ASSERT_NEAR(s.share, 0.0f, 1e-6f);
    }
    ASSERT_NEAR(all, 1.0f, 1e-4f);
    ASSERT_TRUE(sky > 0.05f);
    ASSERT_NEAR(dimmed, surface * (1.0f - sky), 0.01f);
}

TEST(neon_preview_without_rays_and_export_match_the_session) {
    Shot shot;
    shot.canvas = {320, 180};
    shot.camera.bounds = Bounds{{-1.6f, -0.9f}, {1.6f, 0.9f}};
    shot.trace.rays = 50'000;
    NeonLight sign{"sign", {{{-1, 0}}, {{0, 1}, 0, true}, {{1, 0}}}};
    sign.spectrum = light_spectrum_color({1, 0, 0});
    sign.intensity = 0;
    shot.scene.lights = {sign};
    RenderSession session(320, 180);
    const RenderResult unlit = session.render_shot(shot);
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->rays(), 0);
    ASSERT_EQ(ctx.preview->pixels(), unlit.pixels);
    std::get<NeonLight>(shot.scene.lights[0]).intensity = 0.5f;
    const RenderResult lit = session.render_shot(shot);
    ASSERT_TRUE(lit.pixels != unlit.pixels);
    ASSERT_EQ(ctx.final_frame(shot), lit.pixels);
}

TEST(move_assignment_releases_only_the_old_sessions_resources) {
    RenderSession destination(16, 16);
    RenderSession source(16, 16);
    Shot shot = small_shot("prism", 2000);
    shot.canvas = {16, 16};
    source.render_shot(shot);
    const auto before = source.read_light();
    REQUIRE_TRUE(*std::max_element(before.begin(), before.end()) > 0);
    destination = std::move(source);
    ASSERT_EQ(destination.read_light(), before);
}

TEST(the_line_space_border_must_fit_the_texture) {
    RenderSession context(16, 16);
    GLint side = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &side);
    LineSpace space;
    ASSERT_FALSE(space.init(side, 1, Profiling::Off));
}

// While an export renders, the free view before it stays shown, and stays where it is.
TEST(what_is_shown_keeps_its_place_until_something_else_is_shown) {
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    Shot shot = small_shot("prism", 1'000'000);
    shot.trace.batch = 20'000; // several submissions
    const FreeView view{{{-3.0f, -2.0f}, {-1.0f, 0.0f}}, 64, 64};
    ctx.preview->update(shot, shot.scene, 0, {.coarse_while_changing = false}, view);
    const auto before = ctx.preview->pixels();
    ctx.preview->render_final(shot, 0);
    ctx.preview->update(shot, shot.scene, 0);
    REQUIRE_TRUE(ctx.preview->rendering_final());
    ASSERT_EQ(ctx.preview->image_bounds(), view.bounds);
    ASSERT_TRUE(ctx.preview->free());
    ASSERT_EQ(ctx.preview->width(), 64);
    ASSERT_TRUE(ctx.preview->pixels() == before);
    while (ctx.preview->rendering_final()) ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->image_bounds(), frame_bounds(shot));
    ASSERT_FALSE(ctx.preview->free());
    ASSERT_EQ(ctx.preview->width(), shot.canvas.width);
}

// What the GPU has no memory for is said each time it is asked, and is there once it has.
TEST(what_failed_to_be_held_is_asked_for_again) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    Renderer renderer;
    REQUIRE_TRUE(renderer.init());
    Shot shot = small_shot("prism", 1000);
    renderer.resize(64, 36);
    const auto refused = [](const auto& action) {
        static PFNGLBUFFERDATAPROC held;
        held = glBufferData;
        glBufferData = [](GLenum target, GLsizeiptr, const void* data, GLenum usage) { held(target, -1, data, usage); }; // an error
        bool threw = false;
        try {
            action();
        } catch (const std::exception&) {
            threw = true;
        }
        glBufferData = held;
        return threw;
    };
    const auto trace = [&] { renderer.trace_and_draw(shot.trace.to_trace_config(0), 1000); };
    const auto upload = [&] { renderer.upload_scene(shot.scene, camera_bounds(shot)); };
    upload();
    renderer.clear();
    ASSERT_TRUE(refused(trace));
    ASSERT_EQ(renderer.total_rays(), (int64_t)0);
    ASSERT_TRUE(refused(trace));
    trace();
    ASSERT_EQ(renderer.total_rays(), (int64_t)1000);
    ASSERT_TRUE(refused(upload));
    bool traced = true; // half a scene
    try {
        trace();
    } catch (const std::logic_error&) {
        traced = false;
    }
    ASSERT_FALSE(traced);
    upload();
    trace();
}

namespace {

// What the GPU refuses while `action` runs: images of a format, from a width on, or with
// GL_SHADER_STORAGE_BUFFER those buffers. Says whether it threw.
struct Refusal {
    static inline PFNGLTEXSTORAGE2DPROC hold_image;
    static inline PFNGLBUFFERDATAPROC hold_buffer;
    static inline GLenum refused;
    static inline GLsizei from;
    static inline int times; // it was asked for it
};

template <typename Action>
bool throws_without(GLenum refused, const Action& action, GLsizei from = 0) {
    Refusal::hold_image = glTexStorage2D;
    Refusal::hold_buffer = glBufferData;
    Refusal::refused = refused;
    Refusal::from = from;
    Refusal::times = 0;
    glTexStorage2D = [](GLenum target, GLsizei levels, GLenum format, GLsizei width, GLsizei height) {
        const bool refuse = format == Refusal::refused && width >= Refusal::from;
        Refusal::times += refuse;
        Refusal::hold_image(target, levels, format, refuse ? -1 : width, height); // an error
    };
    glBufferData = [](GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
        const bool refuse = target == Refusal::refused;
        Refusal::times += refuse;
        Refusal::hold_buffer(target, refuse ? -1 : size, data, usage);
    };
    bool threw = false;
    try {
        action();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    glTexStorage2D = Refusal::hold_image;
    glBufferData = Refusal::hold_buffer;
    return threw;
}

Shot denoised_shot(const char* name, Canvas canvas = {96, 54}) {
    Shot shot = small_shot(name, 2000);
    shot.canvas = canvas;
    shot.trace.denoise = true;
    return shot;
}

} // namespace

// Of the denoiser too: refused each time, and then the frame is the one it would have been.
TEST(what_the_denoiser_was_refused_is_asked_for_again) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    const Shot shot = denoised_shot("three_spheres");
    const auto frame = [&](Renderer& renderer) {
        const TraceConfig trace = shot.trace.to_trace_config(0);
        renderer.upload_scene(shot.scene, camera_bounds(shot));
        renderer.upload_fills(shot.scene, camera_bounds(shot), trace);
        renderer.clear();
        renderer.trace_and_draw(trace, shot.trace.rays);
        std::vector<uint8_t> pixels;
        renderer.read_pixels(pixels, shot.look);
        return pixels;
    };
    std::vector<uint8_t> expected;
    // Nothing, where the bodies are, the images of light, the weights.
    for (const GLenum refused : {GL_NONE, GL_R32F, GL_RGBA16F, GL_SHADER_STORAGE_BUFFER}) {
        Renderer renderer;
        REQUIRE_TRUE(renderer.init());
        renderer.resize(shot.canvas.width, shot.canvas.height);
        for (int time = 0; refused && time < 2; ++time)
            ASSERT_TRUE(throws_without(refused, [&] { renderer.hold_denoiser(); }));
        const auto pixels = frame(renderer);
        if (!refused) expected = pixels;
        ASSERT_TRUE(pixels == expected);
    }
}

// What does not fit is said before the rays are traced: the frame before is still there. Light alone needs none of it.
TEST(a_session_refuses_to_denoise_before_it_traces) {
    Shot shot = denoised_shot("prism");
    shot.trace.denoise = false;
    RenderSession session(shot.canvas.width, shot.canvas.height);
    session.render_shot(shot);
    const auto before = session.read_light();
    shot.trace.rays = 3000;
    shot.trace.denoise = true;
    ASSERT_TRUE(throws_without(GL_RGBA16F, [&] { session.render_shot(shot); }));
    ASSERT_TRUE(session.read_light() == before);
    ASSERT_FALSE(throws_without(GL_RGBA16F, [&] { session.trace_shot(shot); }));
    ASSERT_TRUE(session.read_light() != before);
}

// A picture that failed on the way is neither shown nor measured as another.
TEST(what_was_not_denoised_is_not_taken_for_what_was) {
    const Shot shot = denoised_shot("prism");
    Shot dim = shot, dark = shot;
    dim.look.exposure -= 2;
    dark.look.exposure -= 4;
    RenderSession fresh(shot.canvas.width, shot.canvas.height), session(shot.canvas.width, shot.canvas.height);
    fresh.trace_shot(dark);
    const double expected = fresh.measure({.tone = true}).tone->mean;

    const auto pixels = session.render_shot(shot).pixels;
    REQUIRE_TRUE(session.measure({.tone = true}).tone->mean != expected);
    static PFNGLDISPATCHCOMPUTEPROC dispatch;
    const auto fails = [&](const Look& look) { // once the light is there, only the denoiser computes
        dispatch = glDispatchCompute;
        glDispatchCompute = [](GLuint x, GLuint y, GLuint z) {
            dispatch(x, y, z);
            glEnable(GL_NONE); // an error
        };
        bool threw = false;
        try {
            session.postprocess(look);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        glDispatchCompute = dispatch;
        return threw;
    };
    ASSERT_TRUE(fails(dim.look));
    ASSERT_TRUE(session.postprocess(shot.look).pixels == pixels);
    session.trace_shot(dark);
    session.read_light(); // all of it is there
    ASSERT_TRUE(fails(dark.look));
    ASSERT_EQ(session.measure({.tone = true}).tone->mean, expected);
}

// What was refused is no change of the shot: a coarser frame would fit, and the two take turns. While it does
// change there is one, and then the size is asked for again.
TEST(a_size_that_was_refused_is_asked_for_once) {
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    Shot shot = denoised_shot("prism", {1200, 800}); // more pixels than while something changes
    shot.trace.denoise = false;
    ctx.preview->update(shot, shot.scene, 0);
    const auto refused = [&] {
        return throws_without(GL_RGBA16F, [&] { ctx.preview->update(shot, shot.scene, 0); }, shot.canvas.width);
    };
    const auto settle = [] { std::this_thread::sleep_for(std::chrono::milliseconds(400)); }; // longer than a change lasts
    const auto refused_once = [&] {
        settle();
        ASSERT_TRUE(refused());
        ASSERT_TRUE(Refusal::times > 0);
        for (int i = 0; i < 3; ++i) {
            ASSERT_TRUE(refused());
            ASSERT_EQ(Refusal::times, 0);
            if (i == 1) settle();
        }
    };
    shot.trace.denoise = true;
    refused_once();
    for (const float gain : {2.0f, 4.0f}) {
        shot.trace.intensity *= gain;
        ASSERT_EQ(refused(), gain == 2.0f); // the second follows soon: something is being dragged
    }
    ASSERT_TRUE(ctx.preview->width() < shot.canvas.width);
    refused_once();
    shot.trace.denoise = false; // the size itself fits
    ASSERT_FALSE(refused());
    settle();
    shot.trace.denoise = true;
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->width(), shot.canvas.width);
}

// The tracers made for the common layouts give the light the general one does, to the bit, whatever the
// scene before was. The other renderer is refused every tracer but the general one.
TEST(every_tracer_gives_the_same_light) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    static PFNGLPROGRAMBINARYPROC from_binary;
    static PFNGLSHADERSOURCEPROC source;
    static int refused_runs;
    static bool refused_constant_index;
    from_binary = glProgramBinary;
    source = glShaderSource;
    refused_runs = 0;
    refused_constant_index = false;
    Renderer chosen, general;
    REQUIRE_TRUE(chosen.init() && general.init());
    const Bounds view{{-1, -1}, {1, 1}};
    Scene scene;
    scene.materials["glass"] = mat_glass(1.5f, 0.0f, 0.5f);
    scene.materials["mirror"] = mat_mirror(0.9f);
    scene.lights.push_back(PointLight{"lamp", {-0.7f, 0.1f}});
    const auto light_of = [&](Renderer& renderer) {
        renderer.resize(64, 64);
        renderer.upload_scene(scene, view);
        renderer.clear();
        TraceConfig trace;
        renderer.trace_and_draw(trace, 20'000);
        std::vector<float> light;
        renderer.read_light(light);
        return light;
    };
    std::vector<std::vector<float>> all;
    const auto compare = [&] {
        const std::vector<float> light = light_of(chosen);
        glProgramBinary = [](GLuint, GLenum, const void*, GLsizei) {};
        glShaderSource = [](GLuint shader, GLsizei n, const GLchar* const* text, const GLint* length) {
            const char* nothing = "";
            const std::string_view shader_source(*text);
            const bool run = shader_source.contains("#define SINGLE_SEGMENT_RUN\n");
            const bool constant = shader_source.contains("#define DISPERSION false\n");
            const bool special = run || constant;
            refused_runs += run;
            refused_constant_index |= constant;
            source(shader, n, special ? &nothing : text, length);
        };
        const std::vector<float> expected = light_of(general);
        glProgramBinary = from_binary;
        glShaderSource = source;
        ASSERT_TRUE(light == expected);
        for (const auto& other : all) ASSERT_TRUE(light != other); // each change is one that the light tells
        all.push_back(light);
    };
    compare(); // nothing but light
    scene.shapes.push_back(Segment{"line", {0.8f, -0.9f}, {0.8f, 0.9f}, "mirror"});
    compare(); // one run of straight pieces
    scene.shapes.push_back(Path{"round", {{{-0.2f, -0.4f}}, {{0.4f, -0.4f}}, {{0.1f, 0.4f}, 0.0f, true}}, "glass", true});
    compare(); // and conics
    scene.materials["glass"].dispersion = 0.02f;
    compare(); // same primitives, a wavelength-dependent index
    scene.shapes.push_back(Ellipse{"egg", {-0.3f, 0.6f}, 0.2f, 0.1f, 0.3f, "glass"});
    compare();
    scene.shapes.push_back(Segment{"on it", {0.8f, -0.3f}, {0.8f, 0.3f}, "coat"});
    scene.materials["coat"] = mat_diffuse(0.5f);
    compare(); // bodies that touch
    for (int i = 0; i < 40; ++i) scene.shapes.push_back(Segment{"s" + std::to_string(i), {-0.9f, -0.9f + 0.04f * (float)i}, {-0.88f, -0.9f + 0.04f * (float)i}, "mirror"});
    compare(); // several runs
    scene.shapes.erase(scene.shapes.begin() + 1, scene.shapes.end());
    all.erase(all.begin() + 1);
    compare(); // and back
    ASSERT_TRUE(refused_runs >= 2);
    ASSERT_TRUE(refused_constant_index);
}
