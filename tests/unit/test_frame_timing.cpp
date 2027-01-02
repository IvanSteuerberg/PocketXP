// SPDX-License-Identifier: MIT
#include "pocketxp/core/frame_timing.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL [test_frame_timing.cpp:%d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void test_steady_60fps() {
    pocketxp::core::FrameTimingSmoother s(0.10, 250.0);
    std::uint64_t t = 1000;
    s.reset_clock(t);
    CHECK(!s.has_sample());
    CHECK(s.fps() == 0.0);

    // 120 frames at 16/17 ms alternating (~16.67 ms average = 60 FPS).
    for (int i = 0; i < 120; ++i) {
        t += (i % 3 == 0) ? 16ULL : 17ULL;
        s.record_tick_ms(t);
    }
    CHECK(s.has_sample());
    CHECK(s.smoothed_frame_ms() > 16.0 && s.smoothed_frame_ms() < 17.3);
    CHECK(s.fps() > 57.5 && s.fps() < 62.5);
}

void test_turbo_2x_no_harmonic_inflation() {
    // In 2x turbo mode, skipped-render odd frames take ~0-1 ms while rendered
    // even frames wait for VSync (~16-17 ms). The true average frame time is
    // ~8.5 ms (~117.6 FPS), NOT ~500+ FPS from averaging instantaneous 1000/dt.
    pocketxp::core::FrameTimingSmoother s(0.10, 250.0);
    std::uint64_t t = 5000;
    s.reset_clock(t);

    for (int i = 0; i < 200; ++i) {
        t += (i % 2 == 0) ? 1ULL : 16ULL;
        s.record_tick_ms(t);
    }
    CHECK(s.smoothed_frame_ms() > 7.5 && s.smoothed_frame_ms() < 9.5);
    CHECK(s.fps() > 105.0 && s.fps() < 130.0);

    // Also test 0ms / 17ms alternation (1ms clock quantization on skipped frames).
    pocketxp::core::FrameTimingSmoother s0(0.10, 250.0);
    std::uint64_t t0 = 9000;
    s0.reset_clock(t0);
    for (int i = 0; i < 200; ++i) {
        t0 += (i % 2 == 0) ? 0ULL : 17ULL;
        s0.record_tick_ms(t0);
    }
    CHECK(s0.smoothed_frame_ms() > 7.0 && s0.smoothed_frame_ms() < 10.0);
    CHECK(s0.fps() > 100.0 && s0.fps() < 135.0);
}

void test_apt_suspend_resume_reset_and_pause_clamp() {
    pocketxp::core::FrameTimingSmoother s(0.10, 250.0);
    std::uint64_t t = 100;
    s.reset_clock(t);
    for (int i = 0; i < 60; ++i) {
        t += 16ULL;
        s.record_tick_ms(t);
    }
    const double fps_before = s.fps();
    CHECK(fps_before > 60.0 && fps_before < 65.0);

    // Simulate lid sleep / HOME menu suspend for 30 seconds, followed by
    // APTHOOK_ONWAKEUP / APTHOOK_ONRESTORE calling reset_clock(now_ms).
    t += 30000ULL;
    s.reset_clock(t);
    t += 16ULL;
    const double dt_after_resume = s.record_tick_ms(t);
    CHECK(std::fabs(dt_after_resume - 16.0) < 0.01);
    CHECK(std::fabs(s.fps() - fps_before) < 0.5);

    // Simulate an unhooked 10-second stall (e.g. heavy SD load) -> must clamp to 250 ms.
    t += 10000ULL;
    const double clamped = s.record_tick_ms(t);
    CHECK(std::fabs(clamped - 250.0) < 0.01);
    CHECK(s.smoothed_frame_ms() < 45.0);
    CHECK(s.fps() > 20.0);
}

void test_non_monotonic_and_initial_zero_frames() {
    pocketxp::core::FrameTimingSmoother s(0.10, 250.0);
    s.reset_clock(2000);
    // Two zero-ms frames followed by a 16ms frame => 3 frames in 16ms (~5.33ms avg).
    s.record_tick_ms(2000);
    s.record_tick_ms(2000);
    CHECK(!s.has_sample());
    s.record_tick_ms(2016);
    CHECK(s.has_sample());
    CHECK(std::fabs(s.smoothed_frame_ms() - (16.0 / 3.0)) < 0.01);

    // Backwards clock step should not corrupt state or underflow uint64_t.
    const double prev_ms = s.smoothed_frame_ms();
    const double dt = s.record_tick_ms(1000);
    CHECK(dt == 0.0);
    CHECK(std::fabs(s.smoothed_frame_ms() - prev_ms) < 0.01);
    CHECK(s.last_tick_ms() == 1000ULL);
}

}  // namespace

int main() {
    test_steady_60fps();
    test_turbo_2x_no_harmonic_inflation();
    test_apt_suspend_resume_reset_and_pause_clamp();
    test_non_monotonic_and_initial_zero_frames();

    if (g_failures == 0) {
        std::printf("test_frame_timing: ALL PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "test_frame_timing: %d FAILED\n", g_failures);
    return 1;
}
