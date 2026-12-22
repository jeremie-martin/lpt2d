// The GUI's preview against the headless path: what the window shows is the
// frame RenderSession renders.

#include "test_harness.h"

#include "headless.h"
#include "objects.h"
#include "preview.h"
#include "scene_ops.h"
#include "scenes.h"
#include "session.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <optional>
#include <thread>
#include <variant>

namespace {

Shot small_shot(const char* name, int64_t rays) {
    Shot shot = *find_builtin_scene(name);
    shot.canvas = {480, 270};
    shot.trace.rays = rays;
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

    PreviewContext() {
        if (gl.init()) preview.emplace();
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

} // namespace

TEST(preview_final_frame_is_the_headless_frame_bit_for_bit) {
    for (const char* name : {"prism", "three_spheres"}) {
        Shot shot = small_shot(name, 700'000);
        shot.trace.batch = 150'000; // four full batches and a tail
        RenderSession session(shot.canvas.width, shot.canvas.height);
        const RenderResult headless = session.render_shot(shot);

        PreviewContext ctx;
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
    const Shot shot = small_shot("prism", 2'000'000);
    RenderSession session(shot.canvas.width, shot.canvas.height);
    const RenderResult headless = session.render_shot(shot);

    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    int steps = 0;
    while (!ctx.preview->complete() && steps < 100000) {
        ctx.preview->update(shot, shot.scene, 0);
        ++steps;
    }
    ASSERT_TRUE(steps > 3); // it was rendered in steps, not at once
    ASSERT_EQ(ctx.preview->rays(), shot.trace.rays);
    ASSERT_TRUE(ctx.preview->uses_line_space());
    // Stepping on does nothing more: the frame has its rays.
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->rays(), shot.trace.rays);

    // Same rays, same look; only the random rounding of lines to pixels differs.
    const double db = psnr(ctx.preview->pixels(), headless.pixels);
    std::printf("    progressive preview vs headless frame: %.1f dB\n", db);
    ASSERT_TRUE(db > 45.0);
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
    shot.look.tonemap = ToneMap::ACES;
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
    Shot shot = *find_builtin_scene("prism"); // 1920 x 1080
    shot.trace.rays = 50'000'000;
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->width(), 1920);
    for (int i = 0; i < 3; ++i) { // a drag: the scene differs at every update
        std::get<PointLight>(shot.scene.lights[0]).position.y += 0.01f;
        ctx.preview->update(shot, shot.scene, 0);
    }
    ASSERT_EQ(ctx.preview->width(), 960);
    ASSERT_FALSE(ctx.preview->complete());
    // Same frame as the full-size one, seen through fewer pixels.
    const Bounds frame = frame_bounds(shot);
    ASSERT_NEAR(ctx.preview->image_bounds().max.x, frame.max.x, 1e-6f);

    std::this_thread::sleep_for(std::chrono::milliseconds(450)); // the drag has stopped
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->width(), 1920);
    const int64_t traced = ctx.preview->rays();
    ASSERT_TRUE(traced > 0);
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_TRUE(ctx.preview->rays() > traced); // and it goes on from there
}

// "Capture" in the Look panel: the reference it computes makes Fixed show the frame as Max does.
TEST(fixed_reference_reproduces_max_normalisation) {
    Shot shot = small_shot("prism", 600'000);
    shot.look.normalize = NormalizeMode::Max;
    RenderSession session(shot.canvas.width, shot.canvas.height);
    const RenderResult by_max = session.render_shot(shot);
    ASSERT_TRUE(by_max.max_hdr > 0.0f);

    PostProcess fixed = shot.look.to_post_process();
    fixed.normalize = NormalizeMode::Fixed;
    fixed.normalize_ref = fixed_reference(by_max.max_hdr, camera_bounds(shot), shot.canvas.width, shot.canvas.height,
                                          by_max.total_rays, by_max.total_rays);
    const RenderResult by_fixed = session.postprocess(fixed);
    ASSERT_TRUE(psnr(by_max.pixels, by_fixed.pixels) > 60.0);

    // The accumulated maximum taken as the reference itself, which is what the GUI used to do, is far off.
    fixed.normalize_ref = by_max.max_hdr;
    ASSERT_TRUE(psnr(by_max.pixels, session.postprocess(fixed).pixels) < 20.0);

    // Captured from a preview at half size and part way through, it is the same reference up to noise.
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    Shot longer = shot;
    longer.trace.rays = 4 * shot.trace.rays;
    while (ctx.preview->rays() < shot.trace.rays) ctx.preview->update(longer, longer.scene, 0, {.divisor = 2});
    const float captured = ctx.preview->fixed_reference();
    const float full = fixed_reference(by_max.max_hdr, camera_bounds(shot), shot.canvas.width, shot.canvas.height,
                                       by_max.total_rays, longer.trace.rays);
    ASSERT_TRUE(captured > 0.5f * full && captured < 2.0f * full);
}
