// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>

namespace pocketxp::core {

// Exponential moving average smoother over frame durations (ms) that derives
// FPS from `1000.0 / smoothed_frame_ms`.
//
// Smoothing frame time instead of instantaneous `1000.0 / dt` avoids Jensen's
// inequality / harmonic-mean FPS inflation when frame durations alternate
// (e.g. 2x turbo alternating 0-2 ms skipped-render frames with 16.7 ms VSync
// frames). Clamping large deltas prevents OS pauses, lid sleep, or asset load
// stalls from poisoning telemetry.
class FrameTimingSmoother {
public:
    static constexpr double kDefaultAlpha = 0.10;
    static constexpr double kDefaultMaxFrameMs = 250.0;
    static constexpr double kMaxReportedFps = 999.9;

    explicit constexpr FrameTimingSmoother(double alpha = kDefaultAlpha,
                                           double max_frame_ms = kDefaultMaxFrameMs) noexcept
        : alpha_(alpha > 0.0 && alpha <= 1.0 ? alpha : kDefaultAlpha),
          max_frame_ms_(max_frame_ms > 1.0 ? max_frame_ms : kDefaultMaxFrameMs) {}

    // Resyncs the reference timestamp (e.g. on boot or APT resume/wakeup)
    // without discarding prior smoothed state or injecting a pause delta.
    void reset_clock(std::uint64_t now_ms) noexcept {
        last_tick_ms_ = now_ms;
        has_tick_ = true;
        pending_zero_frames_ = 0;
    }

    // Clears all state and optionally seeds the clock.
    void clear(std::uint64_t now_ms = 0, bool seed_clock = false) noexcept {
        last_tick_ms_ = now_ms;
        has_tick_ = seed_clock;
        has_sample_ = false;
        pending_zero_frames_ = 0;
        last_frame_ms_ = 0.0;
        smoothed_frame_ms_ = 0.0;
    }

    // Records a frame timestamp in milliseconds. Returns the clamped delta for
    // this frame (0.0 on the very first seeded tick or non-monotonic step).
    double record_tick_ms(std::uint64_t now_ms) noexcept {
        if (!has_tick_) {
            last_tick_ms_ = now_ms;
            has_tick_ = true;
            last_frame_ms_ = 0.0;
            return 0.0;
        }
        if (now_ms < last_tick_ms_) {
            // Clock stepped backwards; resync without corrupting EMA.
            last_tick_ms_ = now_ms;
            last_frame_ms_ = 0.0;
            return 0.0;
        }
        const double raw_dt = static_cast<double>(now_ms - last_tick_ms_);
        last_tick_ms_ = now_ms;
        return record_delta_ms(raw_dt);
    }

    // Records an already-computed frame duration in milliseconds.
    double record_delta_ms(double raw_delta_ms) noexcept {
        const double clamped = std::clamp(raw_delta_ms, 0.0, max_frame_ms_);
        last_frame_ms_ = clamped;

        if (!has_sample_) {
            if (clamped <= 0.0) {
                // Accumulate sub-millisecond frames until the first measurable
                // tick arrives so initial FPS reflects true logic rate.
                ++pending_zero_frames_;
                return clamped;
            }
            const double denom = static_cast<double>(pending_zero_frames_ + 1U);
            smoothed_frame_ms_ = clamped / denom;
            pending_zero_frames_ = 0;
            has_sample_ = true;
            return clamped;
        }

        smoothed_frame_ms_ = smoothed_frame_ms_ * (1.0 - alpha_) + clamped * alpha_;
        return clamped;
    }

    bool has_sample() const noexcept { return has_sample_; }
    double last_frame_ms() const noexcept { return last_frame_ms_; }
    double smoothed_frame_ms() const noexcept { return smoothed_frame_ms_; }

    double fps() const noexcept {
        if (!has_sample_ || smoothed_frame_ms_ <= 1e-3) {
            return 0.0;
        }
        return std::min(kMaxReportedFps, 1000.0 / smoothed_frame_ms_);
    }

    std::uint64_t last_tick_ms() const noexcept { return last_tick_ms_; }

private:
    double alpha_ = kDefaultAlpha;
    double max_frame_ms_ = kDefaultMaxFrameMs;
    std::uint64_t last_tick_ms_ = 0;
    bool has_tick_ = false;
    bool has_sample_ = false;
    std::uint32_t pending_zero_frames_ = 0;
    double last_frame_ms_ = 0.0;
    double smoothed_frame_ms_ = 0.0;
};

}  // namespace pocketxp::core
