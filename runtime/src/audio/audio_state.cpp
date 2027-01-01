// SPDX-License-Identifier: MIT
#include "pocketxp/audio/audio_state.hpp"

#include <algorithm>

namespace pocketxp::audio {

int clamp_audio_volume(int volume) noexcept {
    return std::clamp(volume, 0, 100);
}

int clamp_audio_pitch(int pitch) noexcept {
    return std::clamp(pitch, 50, 150);
}

float volume_to_gain(int volume) noexcept {
    return static_cast<float>(clamp_audio_volume(volume)) / 100.0f;
}

void StreamTrackState::start(const pal::AudioPlayParams& params,
                             std::uint32_t rate,
                             std::uint32_t total,
                             std::uint32_t default_loop_start,
                             std::uint32_t default_loop_length) {
    active = true;
    fading = false;
    fade_gain = 1.0f;
    fade_rate_per_sec = 0.0f;

    volume = clamp_audio_volume(params.volume);
    pitch = clamp_audio_pitch(params.pitch);
    sample_rate = (rate > 0) ? rate : 44100u;
    total_samples = total;

    if (params.loop_length > 0) {
        loop_start = params.loop_start;
        loop_length = params.loop_length;
    } else {
        loop_start = default_loop_start;
        loop_length = default_loop_length;
    }

    if (total_samples > 0 && loop_start >= total_samples) {
        loop_start = 0;
        loop_length = 0;
    } else if (total_samples > 0 && loop_length > 0 &&
               loop_start + loop_length > total_samples) {
        loop_length = total_samples - loop_start;
    }

    if (total_samples > 0 && params.start_pos_samples >= total_samples) {
        position_samples = (loop_length > 0) ? loop_start : 0;
    } else {
        position_samples = params.start_pos_samples;
    }
}

void StreamTrackState::stop() {
    active = false;
    ducked_by_me = false;
    fading = false;
    fade_gain = 1.0f;
    fade_rate_per_sec = 0.0f;
    position_samples = 0;
}

void StreamTrackState::begin_fade(std::uint32_t duration_ms) {
    if (!active) {
        return;
    }
    if (duration_ms == 0) {
        stop();
        return;
    }
    fading = true;
    const float duration_sec = static_cast<float>(duration_ms) / 1000.0f;
    fade_rate_per_sec = (duration_sec > 0.0f) ? (fade_gain / duration_sec) : 1.0f;
}

bool StreamTrackState::update_fade(double delta_seconds) {
    if (!active || !fading || is_effectively_paused() || delta_seconds <= 0.0) {
        return false;
    }
    fade_gain -= fade_rate_per_sec * static_cast<float>(delta_seconds);
    if (fade_gain <= 0.0f) {
        stop();
        return true;
    }
    return false;
}

}  // namespace pocketxp::audio
