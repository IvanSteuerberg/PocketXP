// SPDX-License-Identifier: MIT
#include "audio_headless.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "pocketxp/audio/adpcm_stream.hpp"
#include "pocketxp/audio/ogg_decoder.hpp"
#include "pocketxp/audio/wav_decoder.hpp"

namespace pocketxp::host {
namespace {

std::string lower_extension(const std::string& path) {
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) {
        return {};
    }
    std::string ext = path.substr(dot);
    for (char& ch : ext) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return ext;
}

}  // namespace

bool AudioHeadless::init() {
    initialized_ = true;
    global_paused_ = false;
    for (auto& track : tracks_) {
        track = {};
    }
    for (auto& p : track_paths_) {
        p.clear();
    }
    se_voices_.clear();
    return true;
}

void AudioHeadless::shutdown() {
    stop_all_se();
    for (auto& track : tracks_) {
        track.stop();
    }
    for (auto& p : track_paths_) {
        p.clear();
    }
    global_paused_ = false;
    initialized_ = false;
}

void AudioHeadless::register_virtual_stream(const std::string& path,
                                            std::uint32_t sample_rate,
                                            std::uint32_t total_samples,
                                            std::uint32_t loop_start,
                                            std::uint32_t loop_length) {
    VirtualStreamInfo info{};
    info.sample_rate = (sample_rate > 0) ? sample_rate : 44100u;
    info.total_samples = total_samples;
    info.loop_start = loop_start;
    info.loop_length = loop_length;
    virtual_streams_[path] = info;
}

bool AudioHeadless::resolve_stream_metadata(const std::string& path,
                                            VirtualStreamInfo& out_info) const {
    auto cache_it = se_cache_.find(path);
    if (cache_it != se_cache_.end()) {
        out_info = cache_it->second;
        return true;
    }
    auto virt_it = virtual_streams_.find(path);
    if (virt_it != virtual_streams_.end()) {
        out_info = virt_it->second;
        return true;
    }

    const std::string ext = lower_extension(path);
    if (ext == ".wav") {
        audio::WavDecoder wav;
        if (!wav.open_file(path)) {
            return false;
        }
        out_info.sample_rate = wav.info().sample_rate;
        out_info.total_samples = static_cast<std::uint32_t>(wav.info().total_frames);
        out_info.loop_start = wav.info().loop_start;
        out_info.loop_length = wav.info().loop_length;
        return true;
    }
    if (ext == ".ogg") {
        audio::OggDecoder ogg;
        if (!ogg.open_file(path)) {
            return false;
        }
        out_info.sample_rate = ogg.info().sample_rate;
        out_info.total_samples = static_cast<std::uint32_t>(ogg.info().total_frames);
        out_info.loop_start = ogg.info().loop_start;
        out_info.loop_length = ogg.info().loop_length;
        return true;
    }
    return false;
}

void AudioHeadless::start_track_internal(pal::AudioTrackKind track,
                                         const std::string& path,
                                         const VirtualStreamInfo& info,
                                         const pal::AudioPlayParams& params) {
    if (track == pal::AudioTrackKind::SE) {
        SeVoice voice{};
        voice.path = path;
        voice.state.paused_by_global = global_paused_;
        voice.state.start(params, info.sample_rate, info.total_samples, 0, 0);
        se_voices_.push_back(std::move(voice));
        return;
    }

    const std::size_t idx = track_index(track);
    auto& state = tracks_[idx];
    const bool me_was_active = tracks_[track_index(pal::AudioTrackKind::ME)].active;

    state.paused_by_global = global_paused_;
    state.start(params, info.sample_rate, info.total_samples, info.loop_start, info.loop_length);
    track_paths_[idx] = path;

    if (track == pal::AudioTrackKind::ME) {
        // ME has no loop in RGSS1 and ducks/pauses active BGM until finished.
        state.loop_start = 0;
        state.loop_length = 0;
        auto& bgm = tracks_[track_index(pal::AudioTrackKind::BGM)];
        if (bgm.active) {
            bgm.ducked_by_me = true;
        }
    } else if (track == pal::AudioTrackKind::BGM && me_was_active) {
        // Wait for active ME to finish before resuming the new BGM.
        state.ducked_by_me = true;
    } else if (track == pal::AudioTrackKind::BGM) {
        state.ducked_by_me = false;
    }
}

bool AudioHeadless::play_stream(pal::AudioTrackKind track,
                                const std::string& path,
                                const pal::AudioPlayParams& params) {
    if (!initialized_) {
        return false;
    }
    VirtualStreamInfo info{};
    if (!resolve_stream_metadata(path, info)) {
        return false;
    }
    start_track_internal(track, path, info, params);
    return true;
}

bool AudioHeadless::play_adpcm_stream(pal::AudioTrackKind track,
                                      const pal::AdpcmStreamHeader& header,
                                      const void* data,
                                      std::size_t data_size,
                                      const pal::AudioPlayParams& params) {
    if (!initialized_ || data == nullptr) {
        return false;
    }
    if (!audio::validate_adpcm_payload(header, data_size, nullptr)) {
        return false;
    }
    VirtualStreamInfo info{};
    info.sample_rate = header.sample_rate;
    info.total_samples = header.total_samples;
    info.loop_start = header.loop_start;
    info.loop_length = header.loop_length;
    if (track == pal::AudioTrackKind::SE && !params.cache_key.empty()) {
        se_cache_[params.cache_key] = info;
    }
    start_track_internal(track, "<adpcm-stream>", info, params);
    return true;
}

void AudioHeadless::resume_bgm_if_ducked() {
    auto& bgm = tracks_[track_index(pal::AudioTrackKind::BGM)];
    if (bgm.active && bgm.ducked_by_me) {
        bgm.ducked_by_me = false;
    }
}

void AudioHeadless::stop(pal::AudioTrackKind track) {
    if (track == pal::AudioTrackKind::SE) {
        stop_all_se();
        return;
    }
    const std::size_t idx = track_index(track);
    const bool was_me = (track == pal::AudioTrackKind::ME) && tracks_[idx].active;
    tracks_[idx].stop();
    track_paths_[idx].clear();
    if (was_me) {
        resume_bgm_if_ducked();
    }
}

void AudioHeadless::fade(pal::AudioTrackKind track, std::uint32_t duration_ms) {
    if (track == pal::AudioTrackKind::SE) {
        if (duration_ms == 0) {
            stop_all_se();
        } else {
            for (auto& voice : se_voices_) {
                voice.state.begin_fade(duration_ms);
            }
        }
        return;
    }
    const std::size_t idx = track_index(track);
    const bool was_me = (track == pal::AudioTrackKind::ME) && tracks_[idx].active;
    tracks_[idx].begin_fade(duration_ms);
    if (was_me && !tracks_[idx].active) {
        track_paths_[idx].clear();
        resume_bgm_if_ducked();
    }
}

void AudioHeadless::set_volume(pal::AudioTrackKind track, int volume) {
    const int clamped = audio::clamp_audio_volume(volume);
    if (track == pal::AudioTrackKind::SE) {
        for (auto& voice : se_voices_) {
            voice.state.volume = clamped;
        }
        return;
    }
    tracks_[track_index(track)].volume = clamped;
}

void AudioHeadless::set_pitch(pal::AudioTrackKind track, int pitch) {
    const int clamped = audio::clamp_audio_pitch(pitch);
    if (track == pal::AudioTrackKind::SE) {
        for (auto& voice : se_voices_) {
            voice.state.pitch = clamped;
        }
        return;
    }
    tracks_[track_index(track)].pitch = clamped;
}

void AudioHeadless::advance_stream(pal::AudioTrackKind track, double delta_seconds) {
    const std::size_t idx = track_index(track);
    auto& state = tracks_[idx];
    if (!state.active || state.is_effectively_paused()) {
        return;
    }

    if (state.update_fade(delta_seconds)) {
        track_paths_[idx].clear();
        if (track == pal::AudioTrackKind::ME) {
            resume_bgm_if_ducked();
        }
        return;
    }

    const double rate = static_cast<double>(state.sample_rate) *
                        (static_cast<double>(state.pitch) / 100.0);
    const auto advance = static_cast<std::uint64_t>(std::llround(rate * delta_seconds));
    state.position_samples += advance;

    if (state.total_samples > 0) {
        if (state.loop_length > 0) {
            const std::uint64_t loop_end =
                static_cast<std::uint64_t>(state.loop_start) + state.loop_length;
            if (state.position_samples >= loop_end) {
                const std::uint64_t overshoot = state.position_samples - loop_end;
                state.position_samples = state.loop_start + (overshoot % state.loop_length);
            }
        } else if (state.position_samples >= state.total_samples) {
            state.stop();
            track_paths_[idx].clear();
            if (track == pal::AudioTrackKind::ME) {
                resume_bgm_if_ducked();
            }
        }
    }
}

void AudioHeadless::update(double delta_seconds) {
    if (!initialized_ || delta_seconds <= 0.0) {
        return;
    }

    // Advance ME first; if BGM was ducked at the start of this tick, keep it
    // paused for this tick and resume cleanly on the next tick.
    const bool bgm_was_ducked = tracks_[track_index(pal::AudioTrackKind::BGM)].ducked_by_me;
    advance_stream(pal::AudioTrackKind::ME, delta_seconds);
    if (!bgm_was_ducked) {
        advance_stream(pal::AudioTrackKind::BGM, delta_seconds);
    }
    advance_stream(pal::AudioTrackKind::BGS, delta_seconds);

    for (auto it = se_voices_.begin(); it != se_voices_.end();) {
        auto& state = it->state;
        if (!state.active || state.is_effectively_paused()) {
            ++it;
            continue;
        }
        if (state.update_fade(delta_seconds)) {
            it = se_voices_.erase(it);
            continue;
        }
        const double rate = static_cast<double>(state.sample_rate) *
                            (static_cast<double>(state.pitch) / 100.0);
        const auto advance = static_cast<std::uint64_t>(std::llround(rate * delta_seconds));
        state.position_samples += advance;
        if (state.total_samples > 0 && state.position_samples >= state.total_samples) {
            it = se_voices_.erase(it);
        } else {
            ++it;
        }
    }
}

std::uint64_t AudioHeadless::position_samples(pal::AudioTrackKind track) const {
    if (track == pal::AudioTrackKind::SE) {
        return se_voices_.empty() ? 0 : se_voices_.back().state.position_samples;
    }
    return tracks_[track_index(track)].position_samples;
}

bool AudioHeadless::is_playing(pal::AudioTrackKind track) const {
    if (track == pal::AudioTrackKind::SE) {
        return !se_voices_.empty();
    }
    return tracks_[track_index(track)].active;
}

void AudioHeadless::stop_all_se() {
    se_voices_.clear();
}

void AudioHeadless::pause_all() {
    global_paused_ = true;
    for (auto& state : tracks_) {
        state.paused_by_global = true;
    }
    for (auto& voice : se_voices_) {
        voice.state.paused_by_global = true;
    }
}

void AudioHeadless::resume_all() {
    global_paused_ = false;
    for (auto& state : tracks_) {
        state.paused_by_global = false;
    }
    for (auto& voice : se_voices_) {
        voice.state.paused_by_global = false;
    }
}

bool AudioHeadless::load_se_cache(const std::string& path) {
    VirtualStreamInfo info{};
    if (!resolve_stream_metadata(path, info)) {
        return false;
    }
    se_cache_[path] = info;
    return true;
}

void AudioHeadless::clear_se_cache() {
    se_cache_.clear();
}

bool AudioHeadless::play_cached_se(const std::string& cache_key,
                                   const pal::AudioPlayParams& params) {
    if (!initialized_ || cache_key.empty()) {
        return false;
    }
    const auto it = se_cache_.find(cache_key);
    if (it == se_cache_.end()) {
        return false;
    }
    ++cached_se_hit_count_;
    start_track_internal(pal::AudioTrackKind::SE, cache_key, it->second, params);
    return true;
}

std::string AudioHeadless::active_path(pal::AudioTrackKind track) const {
    if (track == pal::AudioTrackKind::SE) {
        return se_voices_.empty() ? std::string{} : se_voices_.back().path;
    }
    return track_paths_[track_index(track)];
}

float AudioHeadless::effective_gain(pal::AudioTrackKind track) const {
    if (track == pal::AudioTrackKind::SE) {
        return se_voices_.empty() ? 0.0f : se_voices_.back().state.effective_gain();
    }
    return tracks_[track_index(track)].effective_gain();
}

int AudioHeadless::track_volume(pal::AudioTrackKind track) const {
    if (track == pal::AudioTrackKind::SE) {
        return se_voices_.empty() ? 0 : se_voices_.back().state.volume;
    }
    return tracks_[track_index(track)].volume;
}

int AudioHeadless::track_pitch(pal::AudioTrackKind track) const {
    if (track == pal::AudioTrackKind::SE) {
        return se_voices_.empty() ? 100 : se_voices_.back().state.pitch;
    }
    return tracks_[track_index(track)].pitch;
}

bool AudioHeadless::is_se_cached(const std::string& path) const {
    return se_cache_.find(path) != se_cache_.end();
}

}  // namespace pocketxp::host
