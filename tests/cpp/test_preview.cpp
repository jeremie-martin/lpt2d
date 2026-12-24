// The GUI's preview against the headless path: what the window shows is the
// frame RenderSession renders.

#include "test_harness.h"

#include "headless.h"
#include "objects.h"
#include "preview.h"
#include "scene_ops.h"
#include "scenes.h"
#include "session.h"

#include <algorithm>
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
    // Stepping on does nothing more: the frame has its rays.
    ctx.preview->update(shot, shot.scene, 0);
    ASSERT_EQ(ctx.preview->rays(), shot.trace.rays);

    // Same rays, same look; only the random rounding of lines to pixels differs.
    const double db = psnr(ctx.preview->pixels(), headless.pixels);
    std::printf("    progressive preview vs headless frame: %.1f dB\n", db);
    ASSERT_TRUE(db > 45.0);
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
    const float brightest = session.max_light();
    ASSERT_TRUE(brightest > 0.0f);

    PostProcess fixed = shot.look.to_post_process();
    fixed.normalize = NormalizeMode::Fixed;
    fixed.normalize_ref = brightest;
    const RenderResult by_fixed = session.postprocess(fixed);
    ASSERT_TRUE(psnr(by_max.pixels, by_fixed.pixels) > 60.0);

    // Light does not depend on the image size or on the rays traced: captured from a preview
    // at half size and part way through, it is the same reference up to noise.
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    Shot longer = shot;
    longer.trace.rays = 4 * shot.trace.rays;
    while (ctx.preview->rays() < shot.trace.rays) ctx.preview->update(longer, longer.scene, 0, {.divisor = 2});
    const float captured = ctx.preview->fixed_reference();
    ASSERT_TRUE(captured > 0.5f * brightest && captured < 2.0f * brightest);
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

// The free camera: the same light and the same look, on the frame, from wherever it is seen.
TEST(a_free_view_shows_inside_the_frame_what_the_frame_shows) {
    for (const bool by_brightest : {false, true}) {
        Shot shot = small_shot("prism", 1'500'000);
        // The walls stand on the frame; as splitters they let some light out of it.
        REQUIRE_TRUE(shot.scene.materials.count("wall_mirror") == 1);
        shot.scene.materials["wall_mirror"] = mat_splitter(0.95f);
        shot.look.vignette = 0.8f; // both are placed on the frame, which is off centre in the view
        shot.look.vignette_radius = 0.4f;
        shot.look.chromatic_aberration = 0.01f;
        if (by_brightest) {
            shot.look.normalize = NormalizeMode::Max;
            shot.look.normalize_pct = 0.995f;
            shot.look.exposure = 2.0f;
        }
        PreviewContext ctx;
        REQUIRE_TRUE(ctx.preview.has_value());
        ctx.use();
        while (!ctx.preview->complete()) ctx.preview->update(shot, shot.scene, 0);
        ASSERT_FALSE(ctx.preview->free());
        const std::vector<uint8_t> frame = ctx.preview->pixels();

        const FreeView view = view_around(shot, 800, 450, 250, 40);
        ctx.preview->update(shot, shot.scene, 0, {}, view);
        ASSERT_TRUE(ctx.preview->free());
        ASSERT_TRUE(ctx.preview->rays() < shot.trace.rays); // another camera: traced again
        while (!ctx.preview->complete()) ctx.preview->update(shot, shot.scene, 0, {}, view);
        ASSERT_EQ(ctx.preview->width(), 800);
        ASSERT_NEAR(ctx.preview->image_bounds().min.x, view.bounds.min.x, 1e-6f);
        const std::vector<uint8_t> seen = ctx.preview->pixels();
        ASSERT_EQ(seen.size(), (size_t)800 * 450 * 3);
        const double inside = psnr(block(seen, 800, 250, 40, 480, 270), frame);
        // The same block one vignette's width away is another picture.
        const double beside = psnr(block(seen, 800, 150, 100, 480, 270), frame);
        std::printf("    free view against the frame (%s): %.1f dB inside it, %.1f dB beside it\n",
                    by_brightest ? "brightest pixel" : "rays", inside, beside);
        ASSERT_TRUE(inside > 40.0);
        ASSERT_TRUE(beside < 30.0);
        // And the view has light where the frame has none to show: beyond its edge.
        const std::vector<uint8_t> outside = block(seen, 800, 0, 300, 240, 150);
        ASSERT_TRUE(*std::max_element(outside.begin(), outside.end()) > 0);
    }
}

// Chromatic aberration pulls the colours apart away from a centre, which is the frame's wherever the
// frame is in the image: nothing moves there, and the middle of the image is like anywhere else.
TEST(chromatic_aberration_spreads_from_the_centre_of_the_frame_in_a_free_view) {
    Shot shot = small_shot("three_spheres", 600'000);
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    const FreeView view = view_around(shot, 800, 450, 250, 40); // the frame's centre is pixel (490, 175), the image's (400, 225)
    while (!ctx.preview->complete()) ctx.preview->update(shot, shot.scene, 0, {}, view);
    const std::vector<uint8_t> plain = ctx.preview->pixels();
    shot.look.chromatic_aberration = 0.02f;
    ctx.preview->update(shot, shot.scene, 0, {}, view); // the look only: nothing is traced again
    const std::vector<uint8_t> fringed = ctx.preview->pixels();

    const auto change_around = [&](int x, int y) {
        const std::vector<uint8_t> a = block(plain, 800, x - 4, y - 4, 9, 9), b = block(fringed, 800, x - 4, y - 4, 9, 9);
        double sum = 0.0;
        for (size_t i = 0; i < a.size(); ++i) sum += std::abs((double)a[i] - (double)b[i]);
        return sum / (double)a.size();
    };
    const double at_frame_centre = change_around(490, 175), at_image_centre = change_around(400, 225);
    std::printf("    mean change by chromatic aberration: %.2f at the frame's centre, %.2f at the image's\n", at_frame_centre, at_image_centre);
    ASSERT_TRUE(at_frame_centre < 0.5);
    ASSERT_TRUE(at_image_centre > 2.0);
}

TEST(a_free_view_keeps_its_light_while_the_frame_is_moved) {
    Shot shot = small_shot("prism", 50'000'000);
    shot.look.vignette = 0.8f;
    PreviewContext ctx;
    REQUIRE_TRUE(ctx.preview.has_value());
    ctx.use();
    const FreeView view = view_around(shot, 640, 360, 80, 45);
    const PreviewOptions paused{.paused = true, .coarse_while_changing = false};
    for (int i = 0; i < 3; ++i) ctx.preview->update(shot, shot.scene, 0, {}, view);
    const int64_t traced = ctx.preview->rays();
    ASSERT_TRUE(traced > 0);
    const std::vector<uint8_t> before = ctx.preview->pixels();

    // The frame is where the look is placed, not what is traced.
    const Bounds frame = frame_bounds(shot);
    shot.camera = {};
    shot.camera.bounds = Bounds{frame.min + Vec2{0.3f, 0.0f}, frame.max + Vec2{0.3f, 0.0f}};
    ctx.preview->update(shot, shot.scene, 0, paused, view);
    ASSERT_EQ(ctx.preview->rays(), traced);
    ASSERT_TRUE(psnr(ctx.preview->pixels(), before) < 45.0); // the vignette went with it

    FreeView panned = view; // but looking elsewhere starts again
    panned.bounds.min.x += 0.1f;
    panned.bounds.max.x += 0.1f;
    ctx.preview->update(shot, shot.scene, 0, paused, panned);
    ASSERT_EQ(ctx.preview->rays(), (int64_t)0);
    ctx.preview->update(shot, shot.scene, 0, paused); // and so does returning to the frame
    ASSERT_FALSE(ctx.preview->free());
    ASSERT_EQ(ctx.preview->width(), 480);

    // A window has any size: line space takes a raster that is no canvas's.
    const FreeView odd = view_around(shot, 1157, 853, 300, 200);
    ctx.preview->update(shot, shot.scene, 0, {.coarse_while_changing = false}, odd);
    ASSERT_EQ(ctx.preview->width(), 1157);
    ASSERT_EQ(ctx.preview->height(), 853);
    ASSERT_TRUE(ctx.preview->rays() > 0);
    ASSERT_FALSE(ctx.preview->reduced());
    ctx.preview->update(shot, shot.scene, 0, {.divisor = 2, .coarse_while_changing = false}, odd);
    ASSERT_EQ(ctx.preview->width(), 578);
    ASSERT_TRUE(ctx.preview->reduced());
}

// Light adds up: two lights that differ only in intensity share the frame in proportion.
TEST(light_shares_follow_the_lights_intensities) {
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
    ASSERT_TRUE(shares[0].light.id == "strong");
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
        if (!s.light) surface = s.share;
        if (s.light.id == "away") pointing_away = s.share;
    }
    ASSERT_NEAR(total, 1.0f, 1e-4f);
    ASSERT_TRUE(surface > 0.02f);
    ASSERT_NEAR(pointing_away, 0.0f, 1e-6f);

    // A sky is no lamp's: under one, each lamp's share is of more light, and the sky's is with the surfaces'.
    shot.scene.sky.intensity = 0.5f;
    const std::vector<LightShare> under_sky = ctx.preview->light_shares(shot, 0);
    ASSERT_EQ(under_sky.size(), (size_t)4);
    float rest = -1.0f, all = 0.0f;
    for (const LightShare& s : under_sky) {
        all += s.share;
        if (!s.light) rest = s.share;
        if (s.light.id == "away") ASSERT_NEAR(s.share, 0.0f, 1e-6f);
    }
    ASSERT_NEAR(all, 1.0f, 1e-4f);
    ASSERT_TRUE(rest > surface + 0.05f);
}
