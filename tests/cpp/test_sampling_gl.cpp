#include "test_harness.h"

#include "headless.h"
#include "renderer.h"
#include "session.h"
#include "shaders.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace {

Scene beam_and_mirror() {
    Scene scene;
    scene.lights.emplace_back(ProjectorLight{
        .id = "beam", .position = {-0.9f, 0}, .source_radius = 0.1f, .spread = 0,
    });
    scene.materials["mirror"] = mat_mirror(1);
    scene.shapes.emplace_back(Segment{"m", {0, -0.3f}, {0, 0.3f}, "mirror"});
    return scene;
}

} // namespace

TEST(a_missing_layer_cache_costs_rays_but_preserves_the_picture) {
    Shot shot;
    shot.canvas = {64, 36};
    shot.trace.rays = 8192;
    shot.scene.lights = {PointLight{"a", {-0.5f, 0}}, PointLight{"b", {0.5f, 0}}};
    const auto plan = SamplingPlan::measure(shot, 1024, 2);
    RenderSession live(64, 36, Profiling::Off, plan);
    const auto first = live.render_shot(shot); // create the sum without caching
    const auto light = live.read_light();
    {
        static auto status = glCheckFramebufferStatus;
        struct Restore { ~Restore() { glCheckFramebufferStatus = status; } } restore;
        glCheckFramebufferStatus = [](GLenum) -> GLenum {
            glCheckFramebufferStatus = status;
            return GL_FRAMEBUFFER_UNSUPPORTED;
        };
        const auto uncached = live.render_animation_frame(shot, 0);
        ASSERT_TRUE(glCheckFramebufferStatus == status);
        ASSERT_TRUE(first.pixels == uncached.pixels);
        ASSERT_TRUE(light == live.read_light());
    }
    std::get<PointLight>(shot.scene.lights.front()).intensity = 0.5f;
    const auto next = live.render_animation_frame(shot, 1);
    ASSERT_TRUE(next.traced_rays > 0 && next.traced_rays < shot.trace.rays);
    const auto after = live.read_light();
    ASSERT_TRUE(next.pixels == live.render_shot(shot, 1).pixels);
    ASSERT_TRUE(after == live.read_light());
}

TEST(check_both_compute_storage_limits_before_installing_a_policy) {
    for (const auto limits : {ComputeLimits{13, 16}, ComputeLimits{16, 13}}) {
        limits.require_storage(13, "roulette");
        bool refused = false;
        try {
            limits.require_storage(14, "splitting");
        } catch (const std::runtime_error& error) {
            const std::string message(error.what());
            refused = message.contains("splitting") && message.contains("14") && message.contains("13");
        }
        ASSERT_TRUE(refused);
    }
}

TEST(stale_record_estimates_cannot_unbound_traversal_or_replay) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    Renderer r(Sampling::Weighted);
    REQUIRE_TRUE(r.init());
    Scene scene;
    scene.lights.emplace_back(PointLight{});
    for (bool split : {false, true}) {
        ears::Policy plan;
        plan.records = 1; // a pilot where all rays escape immediately
        plan.mode = split ? ears::Mode::Split : ears::Mode::Roulette;
        for (auto& cell : plan.rates) cell = {1, split ? 8.0f : 0.0f};
        r.set_ears(plan);
        r.upload_scene(scene, Bounds{{-1, -1}, {1, 1}});
        for (int depth : {1, 1024, 100000}) {
            const auto rays = r.most_rays(depth);
            ASSERT_TRUE(rays > 0);
            // The first pass leaves at least as much room for replay.
            ASSERT_TRUE(rays * depth * (split ? 2 : 1) <= 64'000'000);
        }
    }
}

TEST(an_oversized_replay_is_rejected_before_it_can_contribute) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    Renderer r(Sampling::Weighted);
    REQUIRE_TRUE(r.init());
    r.resize(64, 36);
    r.set_profiling(Profiling::Counts);
    ears::Policy plan;
    plan.mode = ears::Mode::Split;
    plan.records = 9;
    for (auto& cell : plan.rates) cell = {1, 8};
    r.set_ears(plan);
    r.upload_scene(beam_and_mirror(), Bounds{{-1, -0.5625f}, {1, 0.5625f}});
    TraceConfig cfg;
    cfg.depth = 1024;
    constexpr int n = 16384;
    // This batch has room for every actual segment, but seven full
    // replays per primary would exceed the traversal budget.
    REQUIRE_TRUE(r.most_rays(cfg.depth) >= n);
    r.trace_and_draw(cfg, n);
    REQUIRE_TRUE(r.settle());
    const auto stats = r.profile();
    ASSERT_EQ(stats.extra_paths, 7 * n);
    ASSERT_EQ(stats.segments, 9 * n);
    std::vector<float> first, next;
    r.read_light(first);
    r.clear();
    ASSERT_TRUE(r.most_rays(cfg.depth) * cfg.depth * ears::kChildren <= 64'000'000);
    r.trace_and_draw(cfg, n);
    REQUIRE_TRUE(r.settle());
    r.read_light(next);
    ASSERT_TRUE(first == next);
}

TEST(submissions_learn_density_without_changing_the_light) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    Renderer r;
    REQUIRE_TRUE(r.init());
    r.resize(64, 36);
    auto scene = beam_and_mirror();
    const Bounds bounds{{-1, -0.5625f}, {1, 0.5625f}};
    TraceConfig cfg;
    cfg.depth = 16;
    r.upload_scene(scene, bounds);
    const auto full_depth = r.most_rays(cfg.depth);
    r.trace_and_draw(cfg, 4096);
    REQUIRE_TRUE(r.settle());
    r.clear();
    // Two edges per primary leave room for more rays on the next frame.
    const auto shorter = r.most_rays(cfg.depth);
    ASSERT_TRUE(shorter > full_depth);

    scene.shapes.emplace_back(Segment{"back", {-0.95f, -0.3f}, {-0.95f, 0.3f}, "mirror"});
    r.upload_scene(scene, bounds);
    r.trace_and_draw(cfg, 8192);
    REQUIRE_TRUE(r.settle());
    std::vector<float> light, repeated;
    r.read_light(light);
    r.clear();
    ASSERT_EQ(r.most_rays(cfg.depth), full_depth);
    r.trace_and_draw(cfg, 8192);
    REQUIRE_TRUE(r.settle());
    r.read_light(repeated);
    ASSERT_TRUE(light == repeated);
}

TEST(a_failed_table_upload_keeps_the_previous_rates_and_shader) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    Renderer r(Sampling::Weighted);
    REQUIRE_TRUE(r.init());
    ears::Policy plan;
    plan.records = 3;
    plan.mode = ears::Mode::Split;
    for (auto& cell : plan.rates) cell = {1, 2};
    r.set_ears(plan);
    plan.mode = ears::Mode::Roulette;
    for (auto& cell : plan.rates) cell = {1, 0};
    {
        static auto store = glBufferData;
        struct Restore { ~Restore() { glBufferData = store; } } restore;
        glBufferData = [](GLenum target, GLsizeiptr, const void* data, GLenum usage) {
            store(target, -1, data, usage); // invalid size, forcing an OpenGL error
        };
        bool refused = false;
        try {
            r.set_ears(plan);
        } catch (const std::runtime_error&) {
            refused = true;
        }
        REQUIRE_TRUE(refused);
    }
    const auto scene = beam_and_mirror();
    r.upload_scene(scene, Bounds{{-1, -1}, {1, 1}}, Canvas{64, 64}, RayGrid::Standard, Renderer::Output::Paths);
    TraceConfig cfg;
    cfg.depth = 2;
    Renderer::Paths paths;
    r.append_paths(cfg, 128, paths);
    ASSERT_EQ(paths.rows.size(), size_t(3 * 128 * kSegmentFloats));
}

TEST(split_weight_preserves_the_spatial_profile_of_absorption) {
    // One world unit per pixel. The second edge crosses the centre of
    // the middle column, entirely within one row. Only its latter half
    // can put any light in the column to the right.
    Shot shot;
    shot.canvas = {16, 16};
    shot.camera.bounds = Bounds{{-8, -8}, {8, 8}};
    shot.trace.depth = 2;
    shot.trace.rays = 262144;
    shot.scene.lights.emplace_back(ProjectorLight{
        .id = "beam", .position = {-0.1f, -0.4f}, .direction = {2, 3}, .source_radius = 0, .spread = 0,
    });
    const float radius = std::sqrt(0.13f);
    shot.scene.materials["slab"] = mat_glass(1, 0, std::log(2.0f) / (2 * radius));
    shot.scene.shapes.emplace_back(Circle{"slab", {0.5f, 0.5f}, radius, "slab"});
    // Select the packet renderer while keeping the beam itself white.
    auto tinted = mat_glass(1, 0, 1);
    tinted.color = {1, 0, 0};
    shot.scene.materials["tint"] = tinted;
    shot.scene.shapes.emplace_back(Circle{"other", {4, 1}, 0.5f, "tint"});

    auto neighbour = [&](int n) {
        ears::Policy plan;
        plan.mode = n == 1 ? ears::Mode::Full : ears::Mode::Split;
        plan.records = 1 + n;
        for (auto& cell : plan.rates) cell = {1, float(n)};
        RenderSession session(16, 16, Profiling::Counts, plan);
        session.trace_shot(shot);
        ASSERT_EQ(session.profile().extra_paths, (n - 1) * shot.trace.rays);
        const auto light = session.read_light();
        double right = 0, beam = 0;
        for (int y = 0; y < 16; ++y)
            for (int c = 0; c < 3; ++c) {
                right += light[3 * (16 * y + 9) + c];
                for (int x = 0; x < 16; ++x) beam += light[3 * (16 * y + x) + c];
            }
        std::printf("    %d children, right %.8f total %.8f fraction %.8f\n", n, right, beam, right / beam);
        return right / beam;
    };
    const double full = neighbour(1);
    ASSERT_TRUE(full > 0);
    ASSERT_NEAR(neighbour(8), full, 0.0004);
}

TEST(full_continuation_keeps_faint_paths_that_weighted_roulette_would_stop) {
    Shot shot;
    shot.canvas = {64, 36};
    shot.camera.bounds = Bounds{{-1, -0.5625f}, {1, 0.5625f}};
    shot.scene = beam_and_mirror();
    shot.scene.shapes.emplace_back(Segment{"back", {-0.95f, -0.3f}, {-0.95f, 0.3f}, "mirror"});
    shot.scene.materials["mirror"] = mat_mirror(0.25f);
    shot.trace.depth = 4;
    constexpr int rays = 8192;
    ears::Policy plan;
    plan.mode = ears::Mode::Full;
    RenderSession session(64, 36, Profiling::Off, plan);
    const auto full = session.trace_paths(shot, rays);
    session.clear_ears();
    const auto regular = session.trace_paths(shot, rays);
    const auto count = size_t(rays) * kSegmentFloats;
    ASSERT_TRUE(regular.size() > 3 * count && regular.size() < 4 * count);
    ASSERT_EQ(full.size(), 4 * count);
}

TEST(smooth_split_families_stratify_a_half_probability_event) {
    Shot shot;
    shot.canvas = {64, 36};
    shot.scene = beam_and_mirror();
    shot.scene.materials["mirror"] = mat_splitter(0.5f);
    shot.trace.depth = 2;
    constexpr int rays = 8192;
    for (int n : {2, 4, 8}) {
        ears::Policy plan;
        plan.mode = ears::Mode::Split;
        plan.records = 1 + n;
        for (auto& cell : plan.rates) cell = {1, float(n)};
        RenderSession session(64, 36, Profiling::Off, plan);
        const auto paths = session.trace_paths(shot, rays);
        std::vector<int> reflections(rays);
        for (size_t i = 0; i < paths.size(); i += kSegmentFloats) {
            const int parent = int(paths[i + 11] * (1 << 24));
            if (paths[i + 2] < paths[i]) ++reflections.at(parent);
        }
        const int matched = int(std::ranges::count(reflections, n / 2));
        std::printf("    half splitter, %d children: %d / %d balanced families\n", n, matched, rays);
        ASSERT_EQ(matched, rays);
    }
}

static void check_grid(const char* name, const std::string& source, GLuint width, GLuint height) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    glewExperimental = GL_TRUE;
    REQUIRE_TRUE(glewContextInit() == GLEW_OK);
    const GLuint program = build_gl_program({{GL_COMPUTE_SHADER, source}}, name);
    REQUIRE_TRUE(program);
    GLuint buffer, failures = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof failures, &failures, GL_STREAM_READ);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffer);
    glUseProgram(program);
    glDispatchCompute(width, height, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof failures, &failures);
    glUseProgram(0);
    glDeleteBuffers(1, &buffer);
    glDeleteProgram(program);
    ASSERT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
    ASSERT_EQ(failures, 0u);
}

TEST(dispersive_sampling_preserves_each_positive_lane_and_its_discrete_weight) {
    // The bright wavelength alone rounds the total to 1.0. Test a
    // sub-tick lane on either side of it, with zero lanes interspersed.
    const auto source = std::string("#version 430 core\n") + discrete_glsl + R"(
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) buffer Results { uint failures; };
        void main() {
            int bright = int(gl_WorkGroupID.x), faint = int(gl_WorkGroupID.y);
            vec4 weight = vec4(0.0);
            weight[bright] = 1.0;
            float p;
            if (bright == faint) {
                if (choose_wavelength(0xffffffffu, weight, p) != bright || p != 1.0)
                    atomicAdd(failures, 1u);
                return;
            }
            weight[faint] = 1.0 / 17179869184.0;
            for (uint i = 0u; i < 4u; ++i) {
                uint u = faint < bright ? i : ~i;
                int chosen = choose_wavelength(u, weight, p);
                if (chosen != (i < 2u ? faint : bright)) atomicAdd(failures, 1u);
                if (i < 2u && weight[chosen] / p != 0.125) atomicAdd(failures, 1u);
            }
        }
    )";
    check_grid("wavelength grid", source, 4, 4);
}

TEST(lifetimes_cover_each_stratum_and_each_tick_inside_it) {
    // Include a full 24-bit interval, an odd width after roulette and
    // the smallest allowed reach. Check the neighbouring ticks on both
    // sides of every boundary, including the last tick before wrap.
    const auto source = std::string("#version 430 core\n#define EARS_SPLIT\n#define EARS_CHILDREN ") +
        std::to_string(ears::kChildren) + "\n" + ears_glsl + R"(
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) buffer Results { uint failures; };
        void main() {
            uint widths[3] = uint[3](1u << 24u, 11648377u, 1u << 16u);
            uint width = widths[gl_WorkGroupID.x];
            uint n = gl_WorkGroupID.y + 2u;
            // A randomly placed stratum must also include its odd ticks.
            // Over all parent ticks exactly 'kept' child ticks lie below
            // each threshold. A wrapped n*tick silently misses residues.
            if (width == (1u << 16u)) {
                uint kept = width + 1u;
                uint count = 0u;
                for (uint tick = 0u; tick < width; ++tick) {
                    for (uint child = 0u; child < n; ++child) {
                        lifetime = tick;
                        extent = width;
                        split_lifetime(n, child);
                        count += uint(lifetime < kept);
                    }
                }
                if (count != kept) atomicAdd(failures, 1u);
            }
            for (uint j = 0u; j <= n; ++j) {
                for (int delta = -1; delta <= 1; ++delta) {
                    uint tick = uint(clamp(int(j * width / n) + delta, 0, int(width - 1u)));
                    uint mask = 0u;
                    for (uint child = 0u; child < n; ++child) {
                        lifetime = tick;
                        extent = width;
                        split_lifetime(n, child);
                        mask |= 1u << (lifetime / width);
                    }
                    if (mask != (1u << n) - 1u) atomicAdd(failures, 1u);
                }
            }
        }
    )";
    check_grid("lifetime boundaries", source, 3, ears::kChildren - 1);
}

TEST(stratified_lifetime_predictions_match_measured_suffix_moments) {
    Shot shot;
    shot.canvas = {64, 36};
    shot.camera.bounds = Bounds{{-1, -0.5625f}, {1, 0.5625f}};
    shot.trace.depth = 3;
    shot.scene = beam_and_mirror();
    shot.scene.shapes.emplace_back(Segment{"back", {-0.95f, -0.3f}, {-0.95f, 0.3f}, "mirror"});
    // The full spectrum is close to unit XYZ. Use the actual incident
    // power, since a small change in reach changes the survival count.
    const auto lighting = GPULighting(shot.scene.lights.front(), {});
    const auto& xyz = lighting.lights.front().whole;
    const float power = (xyz[0] + xyz[1] + xyz[2]) / 3;
    // Measure only the third edge. The two mirrors never scatter.
    const ears::Step steps[] = {
        {0, -1, 0, 4, power, 1}, {0, -1, 0, 0, power, 1}, {1, 1, 0, 0, 0, 0},
    };
    ears::Pilot pilot;
    pilot.append(steps, 3);
    const double residual = pilot.evaluate({}).stats.variance;
    constexpr int rays = 8192;
    for (auto [n, reach] : {std::pair{2, 1.0f}, std::pair{3, 1.0f}, std::pair{5, 1.5f}}) {
        ears::Policy plan;
        plan.mode = ears::Mode::Split;
        for (int i = 0; i < ears::kCells; ++i)
            plan.rates[i] = {reach / power, i % 8 >= 4 ? float(n) / power : 0.0f};
        const double predicted = 1.0 + pilot.evaluate(plan).stats.variance - residual;
        RenderSession session(64, 36, Profiling::Off, plan);
        const auto paths = session.trace_paths(shot, rays);
        std::vector<double> suffix(rays);
        for (size_t i = 0; i < paths.size(); i += kSegmentFloats)
            if (paths[i] < -0.93f) suffix.at(size_t(paths[i + 11] * (1 << 24))) += 1.0 / reach;
        double sum2 = 0;
        for (double v : suffix) sum2 += v * v;
        ASSERT_NEAR(predicted, sum2 / rays, 0.002);
    }
}

// Exercise the path estimator independently of how the pilot fits rates.
TEST(ears_roulette_before_and_after_a_split) {
    Shot shot;
    shot.canvas = {160, 90};
    shot.camera.bounds = Bounds{{-1, -0.5625f}, {1, 0.5625f}};
    shot.trace.depth = 5;
    shot.scene.lights.emplace_back(ProjectorLight{
        .id = "beam", .position = {-1, 0.35f}, .source_radius = 0.01f, .spread = 0,
    });
    shot.scene.materials["attenuator"] = mat_mirror(0.25f);
    shot.scene.materials["mirror"] = mat_mirror(1);
    auto bend = [&](const char* id, float x, float y, float dy, const char* material) {
        shot.scene.shapes.emplace_back(Segment{id, {x - 0.05f, y - dy}, {x + 0.05f, y + dy}, material});
    };
    // Right, down, right, up, right. Only the first reflection costs light.
    bend("a", -0.5f, 0.35f, -0.05f, "attenuator");
    bend("b", -0.5f, -0.35f, -0.05f, "mirror");
    bend("c", 0.5f, -0.35f, 0.05f, "mirror");
    bend("d", 0.5f, 0.35f, 0.05f, "mirror");

    // Roulette at b keeps about one ray in four. Make c (in the right
    // half of the 8 by 8 grid) send three copies of each survivor.
    ears::Policy plan;
    plan.records = 5;
    plan.mode = ears::Mode::Split;
    for (int i = 0; i < ears::kCells; ++i)
        plan.rates[i] = {1, i % 8 >= 4 ? 3.0f : 0.0f};

    constexpr int rays = 8192;
    RenderSession session(160, 90, Profiling::Off, plan);
    const auto paths = session.trace_paths(shot, rays);
    std::array<double, 5> energy{};
    std::array<int, 5> count{};
    for (size_t i = 0; i < paths.size(); i += kSegmentFloats) {
        const float x = paths[i], y = paths[i + 1];
        const int edge = x < -0.9f ? 0 : x < 0 ? (y > 0 ? 1 : 2) : (y < 0 ? 3 : 4);
        ++count[edge];
        energy[edge] += paths[i + 4] + paths[i + 5] + paths[i + 6];
    }
    ASSERT_EQ(count[0], rays);
    ASSERT_EQ(count[1], rays);
    ASSERT_NEAR(count[2], rays / 4, 16);
    ASSERT_EQ(count[3], 3 * count[2]);
    ASSERT_EQ(count[4], count[2]); // d keeps exactly one of each family
    for (int i = 1; i < 5; ++i)
        ASSERT_NEAR(energy[i] / energy[0], 0.25, 0.0002);
}

// The first diffuse bounce must replay exactly. At the second, mix
// family sizes in one dispatch and finish with a partial batch.
TEST(ears_replays_mixed_families_across_batches) {
    Shot shot;
    shot.canvas = {160, 90};
    shot.camera.bounds = Bounds{{-1, -0.5625f}, {1, 0.5625f}};
    shot.trace.depth = 3;
    shot.trace.rays = 519;
    shot.trace.batch = 17;
    shot.scene.lights.emplace_back(ProjectorLight{
        .id = "beam", .position = {-0.5f, 0}, .source_radius = 0.3f, .spread = 0,
    });
    shot.scene.materials["white"] = mat_diffuse(1);
    for (auto [id, x] : {std::pair{"a", 0.7f}, std::pair{"b", -0.7f}})
        shot.scene.shapes.emplace_back(Segment{id, {x, -0.4f}, {x, 0.4f}, "white"});

    ears::Policy plan;
    plan.records = 4;
    plan.mode = ears::Mode::Split;
    for (int i = 0; i < ears::kCells; ++i) {
        const float split = i / 8 % 8 < 4 ? 2.0f : 20.0f;
        plan.rates[i] = {1, i % 8 < 4 ? split : 0.0f};
    }

    RenderSession session(160, 90, Profiling::Counts, plan);
    const auto paths = session.trace_paths(shot, shot.trace.rays);
    // Compare the primary's number and the height where it hits the
    // left strip with the start of every outgoing path in its family.
    std::vector<std::pair<float, float>> expected, actual;
    int small = 0, large = 0;
    for (size_t i = 0; i < paths.size(); i += kSegmentFloats) {
        const float number = paths[i + 11];
        if (paths[i] < -0.6f) actual.emplace_back(number, paths[i + 1]);
        if (paths[i] > 0 && std::abs(paths[i + 2] + 0.7f) < 0.001f) {
            const float y = paths[i + 3];
            if (y < 0) ++small;
            else ++large;
            expected.insert(expected.end(), y < 0 ? 2 : ears::kChildren, {number, y});
        }
    }
    ASSERT_TRUE(small > 0 && large > 0 && small + large < shot.trace.rays);
    std::ranges::sort(expected);
    std::ranges::sort(actual);
    ASSERT_TRUE(actual == expected);
    const auto count = 2 * shot.trace.rays + int64_t(expected.size());
    ASSERT_EQ(paths.size(), size_t(count) * kSegmentFloats);

    session.trace_shot(shot);
    const auto profile = session.profile();
    ASSERT_EQ(profile.segments, count);
    ASSERT_EQ(profile.extra_paths, small + (ears::kChildren - 1) * large);
}

// The estimate leaves too little room for a valid batch. Retrying must
// neither double the shared prefix nor count children of the rejected pass.
TEST(ears_retries_a_split_without_counting_it_twice) {
    Shot shot;
    shot.canvas = {160, 90};
    shot.camera.bounds = Bounds{{-1, -0.5625f}, {1, 0.5625f}};
    shot.trace.depth = 100;
    shot.trace.rays = 32768;
    shot.trace.batch = shot.trace.rays;
    shot.scene = beam_and_mirror();

    auto render = [&](int estimate) {
        ears::Policy plan;
        plan.records = estimate;
        plan.mode = ears::Mode::Split;
        for (auto& cell : plan.rates) cell = {1, 2};
        RenderSession session(160, 90, Profiling::Counts, plan);
        session.trace_shot(shot);
        const auto profile = session.profile();
        ASSERT_EQ(profile.segments, 3 * shot.trace.rays);
        ASSERT_EQ(profile.extra_paths, shot.trace.rays);
        return session.read_light();
    };
    const auto full = render(3);
    const auto tight = render(1);
    ASSERT_TRUE(tight == full);
}

TEST(a_single_batch_can_count_more_than_four_billion_deposits) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    Renderer r;
    REQUIRE_TRUE(r.init());
    r.set_profiling(Profiling::Counts);
    r.resize(64, 36);
    r.upload_scene(beam_and_mirror(), Bounds{{-1, -0.5625f}, {1, 0.5625f}});
    TraceConfig cfg;
    cfg.depth = 2;
    r.trace_and_draw(cfg, 1024);
    REQUIRE_TRUE(r.settle());
    const auto first = r.profile();
    REQUIRE_TRUE(first.deposits > 1);
    r.clear();

    // Prime the low word left bound by the clear pass (Stats in
    // linespace_slots.glsl). Cross its boundary with an ordinary draw.
    GLint stats = 0;
    glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 11, &stats);
    REQUIRE_TRUE(stats != 0);
    const uint32_t almost_full = UINT32_MAX;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, GLuint(stats));
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 2 * sizeof(uint32_t), sizeof almost_full, &almost_full);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    for (int i = 0; i < 2; ++i) {
        r.trace_and_draw(cfg, 1024);
        REQUIRE_TRUE(r.settle());
        r.clear();
    }
    ASSERT_EQ(r.profile().segments, 3 * first.segments);
    ASSERT_EQ(r.profile().deposits, 3 * first.deposits + almost_full);
}

// A real slot wrap without hundreds of millions of paths. Split every
// beam in two, then retain one primary in 256 with weight 256. Its many
// bright reflections cross exactly the same two blocks in each direction.
TEST(a_discarded_frame_discards_its_counts_and_keeps_earlier_frames) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    Renderer r(Sampling::Weighted);
    REQUIRE_TRUE(r.init());
    r.set_profiling(Profiling::Counts);
    r.resize(16, 16);
    ears::Policy plan;
    plan.records = 20;
    plan.mode = ears::Mode::Split;
    for (auto& cell : plan.rates) cell = {0, 2};
    r.set_ears(plan);
    Scene scene;
    scene.lights.emplace_back(ProjectorLight{
        .id = "beam", .position = {0, 0.0625f}, .source_radius = 0.001f, .spread = 0,
    });
    scene.materials["mirror"] = mat_mirror(1);
    scene.shapes.emplace_back(Segment{"left", {-0.75f, -1}, {-0.75f, 1}, "mirror"});
    scene.shapes.emplace_back(Segment{"right", {0.75f, -1}, {0.75f, 1}, "mirror"});
    r.upload_scene(scene, Bounds{{-1, -1}, {1, 1}});
    TraceConfig cfg;
    cfg.depth = 2;
    constexpr int rays = 65536;
    r.trace_and_draw(cfg, rays);
    REQUIRE_TRUE(r.settle());
    const auto first = r.profile();
    ASSERT_EQ(first.extra_paths, rays);
    ASSERT_EQ(first.segments, 3 * rays);

    r.clear();
    cfg.depth = 4096;
    r.trace_and_draw(cfg, rays);
    ASSERT_FALSE(r.settle());
    ASSERT_EQ(r.total_rays(), 0);
    ASSERT_EQ(r.profile().extra_paths, first.extra_paths);
    ASSERT_EQ(r.profile().segments, first.segments);
    ASSERT_EQ(r.profile().deposits, first.deposits);
    for (FrameTrace steps(r, cfg, rays); !steps.done();) steps.step();
    const auto total = r.profile();
    ASSERT_EQ(total.extra_paths, 2 * rays);
    ASSERT_EQ(total.segments, 6 * rays + (rays / 256) * (cfg.depth - 2));
    ASSERT_EQ(total.deposits, 2 * total.segments);
}
