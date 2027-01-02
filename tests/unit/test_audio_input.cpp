// SPDX-License-Identifier: MIT
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "host/audio_headless.hpp"
#include "host/input_headless.hpp"
#include "pocketxp/audio/adpcm_stream.hpp"
#include "pocketxp/audio/audio_state.hpp"
#include "pocketxp/audio/ogg_decoder.hpp"
#include "pocketxp/audio/wav_decoder.hpp"
#include "pocketxp/input/control_profile.hpp"
#include "pocketxp/input/input_manager.hpp"

namespace {

int g_failures = 0;

void check_impl(bool condition, const char* expr, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

void push_u16_le(std::vector<std::uint8_t>& buf, std::uint16_t v) {
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void push_i16_le(std::vector<std::uint8_t>& buf, std::int16_t v) {
    std::uint16_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    push_u16_le(buf, bits);
}

void push_u32_le(std::vector<std::uint8_t>& buf, std::uint32_t v) {
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

void push_u64_le(std::vector<std::uint8_t>& buf, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        buf.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

void push_fourcc(std::vector<std::uint8_t>& buf, const char cc[4]) {
    buf.insert(buf.end(), cc, cc + 4);
}

// Synthetic WAV builder with optional odd-sized JUNK chunk and `smpl` loop chunk.
std::vector<std::uint8_t> build_synthetic_wav_pcm16_stereo(
    std::uint32_t sample_rate,
    const std::vector<std::int16_t>& interleaved_samples,
    bool include_smpl,
    std::uint32_t loop_start,
    std::uint32_t loop_end_inclusive) {
    std::vector<std::uint8_t> body;
    push_fourcc(body, "WAVE");

    // Odd-sized JUNK chunk to verify RIFF even-byte padding skip.
    push_fourcc(body, "JUNK");
    push_u32_le(body, 3);
    body.push_back('x');
    body.push_back('y');
    body.push_back('z');
    body.push_back(0);  // pad byte

    // fmt chunk
    push_fourcc(body, "fmt ");
    push_u32_le(body, 16);
    push_u16_le(body, 1);  // PCM
    push_u16_le(body, 2);  // stereo
    push_u32_le(body, sample_rate);
    push_u32_le(body, sample_rate * 4);
    push_u16_le(body, 4);
    push_u16_le(body, 16);

    if (include_smpl) {
        push_fourcc(body, "smpl");
        push_u32_le(body, 36 + 24);
        for (int i = 0; i < 7; ++i) {
            push_u32_le(body, 0);
        }
        push_u32_le(body, 1);  // num_sample_loops
        push_u32_le(body, 0);  // sampler_data
        // SampleLoop struct (24 bytes)
        push_u32_le(body, 0);                   // cue point id
        push_u32_le(body, 0);                   // type (forward)
        push_u32_le(body, loop_start);          // start
        push_u32_le(body, loop_end_inclusive);  // end (inclusive)
        push_u32_le(body, 0);                   // fraction
        push_u32_le(body, 0);                   // play count
    }

    // data chunk
    push_fourcc(body, "data");
    push_u32_le(body, static_cast<std::uint32_t>(interleaved_samples.size() * 2));
    for (std::int16_t s : interleaved_samples) {
        push_i16_le(body, s);
    }

    std::vector<std::uint8_t> wav;
    push_fourcc(wav, "RIFF");
    push_u32_le(wav, static_cast<std::uint32_t>(body.size()));
    wav.insert(wav.end(), body.begin(), body.end());
    return wav;
}

std::vector<std::uint8_t> build_synthetic_wav_pcm8_mono(
    std::uint32_t sample_rate,
    const std::vector<std::uint8_t>& samples) {
    std::vector<std::uint8_t> body;
    push_fourcc(body, "WAVE");

    push_fourcc(body, "fmt ");
    push_u32_le(body, 16);
    push_u16_le(body, 1);
    push_u16_le(body, 1);
    push_u32_le(body, sample_rate);
    push_u32_le(body, sample_rate);
    push_u16_le(body, 1);
    push_u16_le(body, 8);

    push_fourcc(body, "data");
    push_u32_le(body, static_cast<std::uint32_t>(samples.size()));
    body.insert(body.end(), samples.begin(), samples.end());
    if ((samples.size() & 1u) != 0) {
        body.push_back(0);
    }

    std::vector<std::uint8_t> wav;
    push_fourcc(wav, "RIFF");
    push_u32_le(wav, static_cast<std::uint32_t>(body.size()));
    wav.insert(wav.end(), body.begin(), body.end());
    return wav;
}

// Synthetic OggS page wrapper for Vorbis identification & comment packets.
void append_ogg_page(std::vector<std::uint8_t>& out,
                     std::uint32_t serial,
                     std::uint32_t seq,
                     std::uint8_t header_type,
                     const std::vector<std::uint8_t>& packet) {
    push_fourcc(out, "OggS");
    out.push_back(0);  // version
    out.push_back(header_type);
    push_u64_le(out, 0);
    push_u32_le(out, serial);
    push_u32_le(out, seq);
    push_u32_le(out, 0);  // CRC unused by header parser

    std::vector<std::uint8_t> lacing;
    std::size_t rem = packet.size();
    while (rem >= 255) {
        lacing.push_back(255);
        rem -= 255;
    }
    lacing.push_back(static_cast<std::uint8_t>(rem));
    out.push_back(static_cast<std::uint8_t>(lacing.size()));
    out.insert(out.end(), lacing.begin(), lacing.end());
    out.insert(out.end(), packet.begin(), packet.end());
}

std::vector<std::uint8_t> build_synthetic_ogg_headers(
    std::uint32_t sample_rate,
    std::uint8_t channels,
    const std::vector<std::string>& comments) {
    std::vector<std::uint8_t> id_pkt;
    id_pkt.push_back(0x01);
    id_pkt.insert(id_pkt.end(), {'v', 'o', 'r', 'b', 'i', 's'});
    push_u32_le(id_pkt, 0);  // vorbis version
    id_pkt.push_back(channels);
    push_u32_le(id_pkt, sample_rate);
    push_u32_le(id_pkt, 0);
    push_u32_le(id_pkt, 128000);
    push_u32_le(id_pkt, 0);
    id_pkt.push_back(0xB8);
    id_pkt.push_back(0x01);

    std::vector<std::uint8_t> cm_pkt;
    cm_pkt.push_back(0x03);
    cm_pkt.insert(cm_pkt.end(), {'v', 'o', 'r', 'b', 'i', 's'});
    const std::string vendor = "PocketXP-Test";
    push_u32_le(cm_pkt, static_cast<std::uint32_t>(vendor.size()));
    cm_pkt.insert(cm_pkt.end(), vendor.begin(), vendor.end());
    push_u32_le(cm_pkt, static_cast<std::uint32_t>(comments.size()));
    for (const auto& c : comments) {
        push_u32_le(cm_pkt, static_cast<std::uint32_t>(c.size()));
        cm_pkt.insert(cm_pkt.end(), c.begin(), c.end());
    }
    cm_pkt.push_back(0x01);  // framing bit

    std::vector<std::uint8_t> ogg;
    append_ogg_page(ogg, 0x12345678u, 0, 0x02, id_pkt);
    append_ogg_page(ogg, 0x12345678u, 1, 0x00, cm_pkt);
    return ogg;
}

// Simple clean-room test-only Nintendo DSP-ADPCM encoder (uses predictor 0 = zero-order
// and predictor 1 = 1st-order prediction) for round-trip verification tests.
std::vector<std::uint8_t> encode_test_adpcm_channel(
    const std::vector<std::int16_t>& pcm,
    const std::array<std::int16_t, 16>& coefs,
    std::int16_t& hist1,
    std::int16_t& hist2,
    std::uint16_t& first_pred_scale) {
    const std::size_t frame_count =
        (pcm.size() + pocketxp::audio::kAdpcmSamplesPerFrame - 1) /
        pocketxp::audio::kAdpcmSamplesPerFrame;
    std::vector<std::uint8_t> out(frame_count * pocketxp::audio::kAdpcmFrameBytes, 0);

    bool first_frame = true;
    for (std::size_t f = 0; f < frame_count; ++f) {
        std::int64_t best_sq = -1;
        std::uint8_t best_frame[8]{};
        std::int16_t best_h1 = hist1;
        std::int16_t best_h2 = hist2;

        // Evaluate predictor 0 and predictor 1 with scale 0..12.
        for (int pred_idx = 0; pred_idx < 2; ++pred_idx) {
            const std::int32_t c1 = coefs[static_cast<std::size_t>(pred_idx * 2)];
            const std::int32_t c2 = coefs[static_cast<std::size_t>(pred_idx * 2 + 1)];
            for (int scale_exp = 0; scale_exp <= 12; ++scale_exp) {
                const std::int32_t scale = 1 << scale_exp;
                std::uint8_t cand[8]{};
                cand[0] = static_cast<std::uint8_t>((pred_idx << 4) | scale_exp);
                std::int16_t h1 = hist1;
                std::int16_t h2 = hist2;
                std::int64_t sq_err = 0;

                for (std::size_t n = 0; n < pocketxp::audio::kAdpcmSamplesPerFrame; ++n) {
                    const std::size_t sample_idx = f * pocketxp::audio::kAdpcmSamplesPerFrame + n;
                    const std::int32_t target =
                        (sample_idx < pcm.size()) ? pcm[sample_idx] : 0;
                    const std::int64_t pred =
                        static_cast<std::int64_t>(c1) * static_cast<std::int64_t>(h1) +
                        static_cast<std::int64_t>(c2) * static_cast<std::int64_t>(h2);
                    const std::int64_t residual =
                        static_cast<std::int64_t>(target) * 2048 - pred;
                    const std::int64_t step = static_cast<std::int64_t>(scale) * 2048;
                    const std::int64_t half_step = static_cast<std::int64_t>(scale) * 1024;
                    std::int32_t q = 0;
                    if (residual >= 0) {
                        q = static_cast<std::int32_t>((residual + half_step) / step);
                    } else {
                        q = -static_cast<std::int32_t>((-residual + half_step) / step);
                    }
                    q = std::clamp<std::int32_t>(q, -8, 7);
                    const std::uint8_t nibble_u = static_cast<std::uint8_t>(q & 0x0Fu);
                    if ((n & 1u) == 0) {
                        cand[1 + n / 2] = static_cast<std::uint8_t>(nibble_u << 4);
                    } else {
                        cand[1 + n / 2] |= nibble_u;
                    }
                    const std::int64_t acc =
                        static_cast<std::int64_t>(q) * step + pred + 1024;
                    const std::int64_t shifted =
                        (acc >= 0) ? (acc / 2048) : -((-acc + 2047) / 2048);
                    const std::int32_t decoded =
                        static_cast<std::int32_t>(std::clamp<std::int64_t>(shifted, -32768, 32767));
                    const std::int64_t diff = target - decoded;
                    sq_err += diff * diff;
                    h2 = h1;
                    h1 = static_cast<std::int16_t>(decoded);
                }

                if (best_sq < 0 || sq_err < best_sq) {
                    best_sq = sq_err;
                    std::memcpy(best_frame, cand, sizeof(cand));
                    best_h1 = h1;
                    best_h2 = h2;
                }
            }
        }

        if (first_frame) {
            first_pred_scale = best_frame[0];
            first_frame = false;
        }
        std::memcpy(out.data() + f * pocketxp::audio::kAdpcmFrameBytes, best_frame, 8);
        hist1 = best_h1;
        hist2 = best_h2;
    }

    return out;
}

void test_wav_decoder() {
    std::vector<std::int16_t> samples;
    for (int i = 0; i < 16; ++i) {
        samples.push_back(static_cast<std::int16_t>(i * 1000));   // L
        samples.push_back(static_cast<std::int16_t>(-i * 1000));  // R
    }
    const auto wav_bytes = build_synthetic_wav_pcm16_stereo(44100, samples, true, 4, 9);

    pocketxp::audio::WavDecoder wav;
    CHECK(wav.open_memory(wav_bytes.data(), wav_bytes.size()));
    CHECK(wav.is_open());
    CHECK(wav.info().sample_rate == 44100);
    CHECK(wav.info().channels == 2);
    CHECK(wav.info().bits_per_sample == 16);
    CHECK(wav.info().total_frames == 16);
    CHECK(wav.info().has_loop);
    CHECK(wav.info().loop_start == 4);
    CHECK(wav.info().loop_length == 6);  // inclusive [4..9]

    // Read across loop boundary (frames 0..9, then wraps to 4..7).
    std::vector<std::int16_t> out(14 * 2, 0);
    const std::size_t got = wav.read_pcm16(out.data(), 14, true);
    CHECK(got == 14);
    CHECK(out[0] == 0 && out[1] == 0);
    CHECK(out[9 * 2] == 9000 && out[9 * 2 + 1] == -9000);
    CHECK(out[10 * 2] == 4000 && out[10 * 2 + 1] == -4000);
    CHECK(out[13 * 2] == 7000 && out[13 * 2 + 1] == -7000);

    // Non-looping seek to end.
    CHECK(wav.seek_frame(14));
    std::int16_t tail[8]{};
    CHECK(wav.read_pcm16(tail, 4, false) == 2);
    CHECK(tail[0] == 14000 && tail[2] == 15000);

    // PCM8 mono conversion check.
    const auto wav8 = build_synthetic_wav_pcm8_mono(22050, {0, 128, 255});
    CHECK(wav.open_memory(wav8.data(), wav8.size()));
    std::int16_t pcm8_out[3]{};
    CHECK(wav.read_pcm16(pcm8_out, 3, false) == 3);
    CHECK(pcm8_out[0] == -32768);
    CHECK(pcm8_out[1] == 0);
    CHECK(pcm8_out[2] == 32512);

    // Reject truncated data.
    CHECK(!wav.open_memory(wav_bytes.data(), 10));
}

void test_ogg_loop_tags() {
    std::uint32_t start = 0;
    std::uint32_t length = 0;
    bool has_loop = false;

    CHECK(pocketxp::audio::parse_vorbis_comment_loop_tags(
        {"TITLE=Synthetic", "loopstart=12345", "LoopLength=67890"}, start, length, has_loop));
    CHECK(has_loop);
    CHECK(start == 12345);
    CHECK(length == 67890);

    CHECK(!pocketxp::audio::parse_vorbis_comment_loop_tags(
        {"LOOPSTART=-5", "LOOPLENGTH=100"}, start, length, has_loop));
    CHECK(!has_loop);

    const auto ogg_bytes = build_synthetic_ogg_headers(
        48000, 2, {"ARTIST=UnitTest", "LOOPSTART=4096", "LOOPLENGTH=16384"});
    pocketxp::audio::OggDecoder ogg;
    CHECK(ogg.open_memory(ogg_bytes.data(), ogg_bytes.size()));
    CHECK(ogg.info().sample_rate == 48000);
    CHECK(ogg.info().channels == 2);
    CHECK(ogg.info().has_loop);
    CHECK(ogg.info().loop_start == 4096);
    CHECK(ogg.info().loop_length == 16384);

    // Invalid OGG capture rejected.
    const std::uint8_t bad[32]{'B', 'A', 'D', '!'};
    CHECK(!ogg.open_memory(bad, sizeof(bad)));

    // LOOPSTART without LOOPLENGTH enables loop-to-end (length=0 sentinel).
    const auto ogg_start_only = build_synthetic_ogg_headers(
        44100, 2, {"LOOPSTART=2048"});
    CHECK(ogg.open_memory(ogg_start_only.data(), ogg_start_only.size()));
    CHECK(ogg.info().has_loop);
    CHECK(ogg.info().loop_start == 2048);
    CHECK(ogg.info().loop_length == 0);

    // Explicit LOOPLENGTH=0 disables loop and must leave start/length zeroed.
    const auto ogg_zero_len = build_synthetic_ogg_headers(
        44100, 2, {"LOOPSTART=2048", "LOOPLENGTH=0"});
    CHECK(ogg.open_memory(ogg_zero_len.data(), ogg_zero_len.size()));
    CHECK(!ogg.info().has_loop);
    CHECK(ogg.info().loop_start == 0);
    CHECK(ogg.info().loop_length == 0);

    // set_loop_points must handle uint32 overflow safely (loop_start + loop_length wraps).
    ogg.set_loop_points(1000, 0xFFFFFFFFu);
    CHECK(ogg.info().has_loop);
    CHECK(ogg.info().loop_start == 1000);
    CHECK(ogg.info().loop_length == 0xFFFFFFFFu);

    // Multi-page Vorbis comment packet (>255 bytes spanning OggS continuation page)
    // plus an interleaved page from a different logical serial number.
    std::vector<std::uint8_t> id_pkt;
    id_pkt.push_back(0x01);
    id_pkt.insert(id_pkt.end(), {'v', 'o', 'r', 'b', 'i', 's'});
    push_u32_le(id_pkt, 0);
    id_pkt.push_back(1);
    push_u32_le(id_pkt, 32000);
    push_u32_le(id_pkt, 0);
    push_u32_le(id_pkt, 96000);
    push_u32_le(id_pkt, 0);
    id_pkt.push_back(0xB8);
    id_pkt.push_back(0x01);

    const std::string long_pad = "COMMENT=" + std::string(300, 'A');
    const std::vector<std::string> mp_comments = {long_pad, "LOOPSTART=512", "LOOPLENGTH=1024"};
    std::vector<std::uint8_t> cm_pkt;
    cm_pkt.push_back(0x03);
    cm_pkt.insert(cm_pkt.end(), {'v', 'o', 'r', 'b', 'i', 's'});
    const std::string vendor = "PocketXP-MultiPage";
    push_u32_le(cm_pkt, static_cast<std::uint32_t>(vendor.size()));
    cm_pkt.insert(cm_pkt.end(), vendor.begin(), vendor.end());
    push_u32_le(cm_pkt, static_cast<std::uint32_t>(mp_comments.size()));
    for (const auto& c : mp_comments) {
        push_u32_le(cm_pkt, static_cast<std::uint32_t>(c.size()));
        cm_pkt.insert(cm_pkt.end(), c.begin(), c.end());
    }
    cm_pkt.push_back(0x01);

    // Split cm_pkt across two OggS pages with lacing=255 on page 1 and continuation flag=0x01 on page 2.
    std::vector<std::uint8_t> mp_ogg;
    append_ogg_page(mp_ogg, 0xCAFEBABEu, 0, 0x02, id_pkt);
    // Interleaved unrelated serial page (must be ignored).
    append_ogg_page(mp_ogg, 0xDEADBEEFu, 0, 0x02, {0x01, 'o', 't', 'h', 'e', 'r'});

    push_fourcc(mp_ogg, "OggS");
    mp_ogg.push_back(0);
    mp_ogg.push_back(0x00);
    push_u64_le(mp_ogg, 0);
    push_u32_le(mp_ogg, 0xCAFEBABEu);
    push_u32_le(mp_ogg, 1);
    push_u32_le(mp_ogg, 0);
    mp_ogg.push_back(1);    // 1 segment of 255 bytes (continues on next page)
    mp_ogg.push_back(255);
    mp_ogg.insert(mp_ogg.end(), cm_pkt.begin(), cm_pkt.begin() + 255);

    const std::vector<std::uint8_t> cm_tail(cm_pkt.begin() + 255, cm_pkt.end());
    append_ogg_page(mp_ogg, 0xCAFEBABEu, 2, 0x01, cm_tail);

    CHECK(ogg.open_memory(mp_ogg.data(), mp_ogg.size()));
    CHECK(ogg.info().sample_rate == 32000);
    CHECK(ogg.info().channels == 1);
    CHECK(ogg.info().has_loop);
    CHECK(ogg.info().loop_start == 512);
    CHECK(ogg.info().loop_length == 1024);
}

void test_adpcm_round_trip_and_streaming() {
    constexpr std::uint32_t kSamples = 112;  // 8 ADPCM frames = 64 bytes/ch
    constexpr std::uint16_t kBlockSize = 32; // 2 interleaved blocks per channel!
    constexpr double kPi = 3.14159265358979323846;

    std::vector<std::int16_t> orig_l(kSamples);
    std::vector<std::int16_t> orig_r(kSamples);
    for (std::uint32_t i = 0; i < kSamples; ++i) {
        orig_l[i] = static_cast<std::int16_t>(
            12000.0 * std::sin(2.0 * kPi * static_cast<double>(i) / 28.0));
        orig_r[i] = static_cast<std::int16_t>(
            10000.0 * std::cos(2.0 * kPi * static_cast<double>(i) / 28.0));
    }

    pocketxp::pal::AdpcmStreamHeader hdr{};
    hdr.sample_rate = 32728;
    hdr.channels = 2;
    hdr.flags = 0;
    hdr.block_size = kBlockSize;
    hdr.total_samples = kSamples;
    hdr.loop_start = 0;
    hdr.loop_length = kSamples;

    // Predictor 0: silence/zero-pred, Predictor 1: first-order [0.9375, 0].
    hdr.channel_coefs[0].coefs = {0, 0, 1920, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    hdr.channel_coefs[1].coefs = {0, 0, 1920, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

    std::int16_t hl1 = 0, hl2 = 0, hr1 = 0, hr2 = 0;
    const auto enc_l = encode_test_adpcm_channel(
        orig_l, hdr.channel_coefs[0].coefs, hl1, hl2,
        hdr.channel_coefs[0].initial_predictor_scale);
    const auto enc_r = encode_test_adpcm_channel(
        orig_r, hdr.channel_coefs[1].coefs, hr1, hr2,
        hdr.channel_coefs[1].initial_predictor_scale);
    hdr.channel_coefs[0].loop_predictor_scale = hdr.channel_coefs[0].initial_predictor_scale;
    hdr.channel_coefs[1].loop_predictor_scale = hdr.channel_coefs[1].initial_predictor_scale;

    CHECK(enc_l.size() == 64);
    CHECK(enc_r.size() == 64);

    // Build serialized AUD_ADPCM stream: header + 2 interleaved blocks (L0, R0, L1, R1).
    std::vector<std::uint8_t> stream = pocketxp::audio::serialize_adpcm_header(hdr);
    for (std::size_t blk = 0; blk < 2; ++blk) {
        stream.insert(stream.end(), enc_l.begin() + blk * kBlockSize,
                      enc_l.begin() + (blk + 1) * kBlockSize);
        stream.insert(stream.end(), enc_r.begin() + blk * kBlockSize,
                      enc_r.begin() + (blk + 1) * kBlockSize);
    }

    pocketxp::pal::AdpcmStreamHeader parsed{};
    std::size_t data_off = 0;
    std::string err;
    CHECK(pocketxp::audio::parse_adpcm_stream(stream.data(), stream.size(), parsed, data_off, &err));
    CHECK(data_off == 20 + 2 * 44);
    CHECK(parsed.sample_rate == 32728);
    CHECK(parsed.channels == 2);
    CHECK(parsed.block_size == kBlockSize);
    CHECK(parsed.total_samples == kSamples);

    pocketxp::audio::AdpcmBlockStreamer streamer;
    CHECK(streamer.open_memory(stream.data(), stream.size()));

    // Verify raw chunk streaming across blocks and loop wrap.
    std::uint8_t ch0_blk[kBlockSize]{};
    std::uint8_t ch1_blk[kBlockSize]{};
    std::uint8_t* dst_ptrs[2] = {ch0_blk, ch1_blk};
    pocketxp::audio::AdpcmDecodeState states[2]{};
    bool is_seed = false;
    CHECK(streamer.read_adpcm_chunk(dst_ptrs, kBlockSize, true, states, is_seed) == 56);
    CHECK(is_seed);
    CHECK(std::memcmp(ch0_blk, enc_l.data(), kBlockSize) == 0);
    CHECK(std::memcmp(ch1_blk, enc_r.data(), kBlockSize) == 0);
    CHECK(streamer.read_adpcm_chunk(dst_ptrs, kBlockSize, true, states, is_seed) == 56);
    CHECK(!is_seed);
    CHECK(std::memcmp(ch0_blk, enc_l.data() + kBlockSize, kBlockSize) == 0);
    CHECK(std::memcmp(ch1_blk, enc_r.data() + kBlockSize, kBlockSize) == 0);
    // Next read wraps back to sample 0 with seed flag set!
    CHECK(streamer.read_adpcm_chunk(dst_ptrs, kBlockSize, true, states, is_seed) == 56);
    CHECK(is_seed);

    // Reference PCM16 round-trip accuracy check (signal-to-noise ratio > 25 dB).
    streamer.reset();
    std::vector<std::int16_t> decoded(kSamples * 2, 0);
    CHECK(streamer.read_pcm16(decoded.data(), kSamples, false) == kSamples);
    double sig_pow = 0.0;
    double err_pow = 0.0;
    for (std::uint32_t i = 0; i < kSamples; ++i) {
        const double dl = static_cast<double>(orig_l[i]) - static_cast<double>(decoded[i * 2]);
        const double dr = static_cast<double>(orig_r[i]) - static_cast<double>(decoded[i * 2 + 1]);
        sig_pow += static_cast<double>(orig_l[i]) * orig_l[i] +
                   static_cast<double>(orig_r[i]) * orig_r[i];
        err_pow += dl * dl + dr * dr;
    }
    const double snr_db = 10.0 * std::log10(sig_pow / std::max(err_pow, 1.0));
    CHECK(snr_db > 25.0);

    // Loop wrap check on reference PCM16 read.
    streamer.reset();
    std::vector<std::int16_t> looped((kSamples + 14) * 2, 0);
    CHECK(streamer.read_pcm16(looped.data(), kSamples + 14, true) == kSamples + 14);
    for (int i = 0; i < 14; ++i) {
        CHECK(looped[(kSamples + i) * 2] == decoded[i * 2]);
        CHECK(looped[(kSamples + i) * 2 + 1] == decoded[i * 2 + 1]);
    }

    // Explicit seek_sample check (exact PCM16 parity + frame-aligned HW ADPCM chunk).
    CHECK(streamer.seek_sample(35, false));
    CHECK(streamer.tell_sample() == 35);
    std::vector<std::int16_t> tail_pcm((kSamples - 35) * 2, 0);
    CHECK(streamer.read_pcm16(tail_pcm.data(), kSamples - 35, false) == kSamples - 35);
    for (std::uint32_t i = 0; i < kSamples - 35; ++i) {
        CHECK(tail_pcm[i * 2] == decoded[(35 + i) * 2]);
        CHECK(tail_pcm[i * 2 + 1] == decoded[(35 + i) * 2 + 1]);
    }

    // Frame-aligned seek (60 -> 56 = start of block 1) emits block 1 with seed flag.
    CHECK(streamer.seek_sample(60, true));
    CHECK(streamer.tell_sample() == 56);
    CHECK(streamer.read_adpcm_chunk(dst_ptrs, kBlockSize, false, states, is_seed) == 56);
    CHECK(is_seed);
    CHECK(std::memcmp(ch0_blk, enc_l.data() + kBlockSize, kBlockSize) == 0);
    CHECK(std::memcmp(ch1_blk, enc_r.data() + kBlockSize, kBlockSize) == 0);

    // Out-of-range seek clamps cleanly to total_samples and returns 0 at EOF.
    CHECK(streamer.seek_sample(99999, true));
    CHECK(streamer.tell_sample() == kSamples);
    CHECK(streamer.read_adpcm_chunk(dst_ptrs, kBlockSize, false, states, is_seed) == 0);

    // Reject bad block_size and truncated payload.
    CHECK(!pocketxp::audio::parse_adpcm_stream(stream.data(), stream.size() - 8, parsed, data_off));
    auto bad_blk = hdr;
    bad_blk.block_size = 10;
    CHECK(!pocketxp::audio::validate_adpcm_payload(bad_blk, 1000));

    // Corrupt header rejection: null/short/channels/rate/total/block/loop/truncated.
    {
        pocketxp::pal::AdpcmStreamHeader bad{};
        std::size_t bad_off = 0;
        std::string perr;
        CHECK(!pocketxp::audio::parse_adpcm_stream(nullptr, 0, bad, bad_off, &perr));
        CHECK(!perr.empty());
        CHECK(!pocketxp::audio::parse_adpcm_stream(stream.data(), 19, bad, bad_off, &perr));
        CHECK(!pocketxp::audio::parse_adpcm_stream(stream.data(), 20 + 10, bad, bad_off, &perr));
        CHECK(!pocketxp::audio::parse_adpcm_stream(stream.data(), 20 + 2 * 44, bad, bad_off,
                                                   &perr));

        auto zero_rate = stream;
        for (std::size_t i = 0; i < 4; ++i) {
            zero_rate[i] = 0;
        }
        CHECK(!pocketxp::audio::parse_adpcm_stream(zero_rate.data(), zero_rate.size(), bad,
                                                   bad_off, &perr));

        auto zero_total = stream;
        for (std::size_t i = 8; i < 12; ++i) {
            zero_total[i] = 0;
        }
        CHECK(!pocketxp::audio::parse_adpcm_stream(zero_total.data(), zero_total.size(), bad,
                                                   bad_off, &perr));

        auto bad_block = stream;
        bad_block[6] = 10;
        bad_block[7] = 0;
        CHECK(!pocketxp::audio::parse_adpcm_stream(bad_block.data(), bad_block.size(), bad,
                                                   bad_off, &perr));

        auto bad_loop = stream;
        // loop_start == total_samples (112) with loop_length == 1.
        bad_loop[12] = static_cast<std::uint8_t>(kSamples & 0xFFu);
        bad_loop[13] = static_cast<std::uint8_t>((kSamples >> 8) & 0xFFu);
        bad_loop[14] = 0;
        bad_loop[15] = 0;
        bad_loop[16] = 1;
        bad_loop[17] = 0;
        bad_loop[18] = 0;
        bad_loop[19] = 0;
        CHECK(!pocketxp::audio::parse_adpcm_stream(bad_loop.data(), bad_loop.size(), bad, bad_off,
                                                   &perr));

        auto bad_ch = stream;
        bad_ch[4] = 0;
        CHECK(!pocketxp::audio::parse_adpcm_stream(bad_ch.data(), bad_ch.size(), bad, bad_off,
                                                   &perr));
        bad_ch[4] = 3;
        CHECK(!pocketxp::audio::parse_adpcm_stream(bad_ch.data(), bad_ch.size(), bad, bad_off,
                                                   &perr));

        pocketxp::audio::AdpcmBlockStreamer reject;
        CHECK(!reject.open_memory(stream.data(), stream.size() - 1));
        CHECK(!reject.is_open());
        CHECK(!reject.last_error().empty());
        CHECK(!reject.open_memory(stream.data(), 10));
    }
}

void test_headless_audio_state_machine() {
    pocketxp::host::AudioHeadless audio;
    CHECK(audio.init());
    CHECK(audio.is_initialized());

    audio.register_virtual_stream("bgm/theme", 44100, 88200, 22050, 44100);
    audio.register_virtual_stream("bgs/rain", 44100, 44100, 0, 44100);
    audio.register_virtual_stream("me/fanfare", 44100, 44100, 0, 0);
    audio.register_virtual_stream("se/click", 44100, 4410, 0, 0);

    // Missing file fails cleanly.
    CHECK(!audio.play_stream(pocketxp::pal::AudioTrackKind::BGM, "bgm/missing.wav", {}));

    // Start BGM at 120% pitch, advance 0.5 s -> 26460 samples.
    pocketxp::pal::AudioPlayParams p{};
    p.volume = 80;
    p.pitch = 120;
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::BGM, "bgm/theme", p));
    CHECK(audio.is_playing(pocketxp::pal::AudioTrackKind::BGM));
    audio.update(0.5);
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 26460);

    // Play ME -> ducks/pauses BGM at 26460!
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::ME, "me/fanfare", {}));
    CHECK(audio.is_playing(pocketxp::pal::AudioTrackKind::ME));
    CHECK(audio.is_bgm_ducked());
    audio.update(0.5);
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 26460);
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::ME) == 22050);

    // ME finishes -> BGM automatically resumes from saved position!
    audio.update(0.6);
    CHECK(!audio.is_playing(pocketxp::pal::AudioTrackKind::ME));
    CHECK(!audio.is_bgm_ducked());
    audio.update(0.5);
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 52920);

    // Loop wrap check (loop_start=22050, loop_len=44100 -> loop_end=66150).
    audio.update(0.5);  // +26460 -> 79380 -> wraps to 22050 + 13230 = 35280
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 35280);

    // Stopping BGM while ME plays keeps BGM stopped after ME finishes.
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::ME, "me/fanfare", {}));
    audio.stop(pocketxp::pal::AudioTrackKind::BGM);
    audio.update(1.5);
    CHECK(!audio.is_playing(pocketxp::pal::AudioTrackKind::BGM));

    // Linear fade ramp to silence and auto-stop.
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::BGS, "bgs/rain", {100, 100, 0, 0, 0, {}}));
    audio.fade(pocketxp::pal::AudioTrackKind::BGS, 1000);
    audio.update(0.5);
    CHECK(audio.is_playing(pocketxp::pal::AudioTrackKind::BGS));
    CHECK(std::fabs(audio.effective_gain(pocketxp::pal::AudioTrackKind::BGS) - 0.5f) < 0.02f);
    audio.update(0.6);
    CHECK(!audio.is_playing(pocketxp::pal::AudioTrackKind::BGS));

    // Polyphonic SE + cache + pause/resume.
    CHECK(audio.load_se_cache("se/click"));
    CHECK(audio.is_se_cached("se/click"));
    CHECK(audio.se_cache_size() == 1);
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::SE, "se/click", {}));
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::SE, "se/click", {}));
    CHECK(audio.se_voice_count() == 2);
    CHECK(audio.is_playing(pocketxp::pal::AudioTrackKind::SE));
    audio.pause_all();
    audio.update(0.2);
    CHECK(audio.se_voice_count() == 2);
    audio.resume_all();
    audio.stop_all_se();
    CHECK(audio.se_voice_count() == 0);
    audio.clear_se_cache();
    CHECK(audio.se_cache_size() == 0);

    // ME fade-out completion resumes ducked BGM.
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::BGM, "bgm/theme", {100, 100, 0, 0, 0, {}}));
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::ME, "me/fanfare", {100, 100, 0, 0, 0, {}}));
    CHECK(audio.is_bgm_ducked());
    audio.fade(pocketxp::pal::AudioTrackKind::ME, 1000);
    audio.update(0.6);
    CHECK(audio.is_playing(pocketxp::pal::AudioTrackKind::ME));
    CHECK(audio.is_bgm_ducked());
    audio.update(0.5);
    CHECK(!audio.is_playing(pocketxp::pal::AudioTrackKind::ME));
    CHECK(!audio.is_bgm_ducked());
    audio.stop(pocketxp::pal::AudioTrackKind::BGM);

    // Zero-duration fade stops immediately.
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::BGS, "bgs/rain", {100, 100, 0, 0, 0, {}}));
    audio.fade(pocketxp::pal::AudioTrackKind::BGS, 0);
    CHECK(!audio.is_playing(pocketxp::pal::AudioTrackKind::BGS));
    CHECK(!audio.is_playing(pocketxp::pal::AudioTrackKind::BGM));

    // Volume/pitch clamping helpers and backend enforcement.
    CHECK(pocketxp::audio::clamp_audio_volume(-10) == 0);
    CHECK(pocketxp::audio::clamp_audio_volume(0) == 0);
    CHECK(pocketxp::audio::clamp_audio_volume(50) == 50);
    CHECK(pocketxp::audio::clamp_audio_volume(100) == 100);
    CHECK(pocketxp::audio::clamp_audio_volume(250) == 100);
    CHECK(pocketxp::audio::clamp_audio_pitch(0) == 50);
    CHECK(pocketxp::audio::clamp_audio_pitch(50) == 50);
    CHECK(pocketxp::audio::clamp_audio_pitch(100) == 100);
    CHECK(pocketxp::audio::clamp_audio_pitch(150) == 150);
    CHECK(pocketxp::audio::clamp_audio_pitch(999) == 150);
    CHECK(std::fabs(pocketxp::audio::volume_to_gain(-5) - 0.0f) < 1e-6f);
    CHECK(std::fabs(pocketxp::audio::volume_to_gain(50) - 0.5f) < 1e-6f);
    CHECK(std::fabs(pocketxp::audio::volume_to_gain(999) - 1.0f) < 1e-6f);

    pocketxp::pal::AudioPlayParams extreme{};
    extreme.volume = -30;
    extreme.pitch = 999;
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::BGM, "bgm/theme", extreme));
    CHECK(audio.track_volume(pocketxp::pal::AudioTrackKind::BGM) == 0);
    CHECK(audio.track_pitch(pocketxp::pal::AudioTrackKind::BGM) == 150);
    CHECK(std::fabs(audio.effective_gain(pocketxp::pal::AudioTrackKind::BGM)) < 1e-6f);
    audio.set_volume(pocketxp::pal::AudioTrackKind::BGM, 250);
    audio.set_pitch(pocketxp::pal::AudioTrackKind::BGM, 1);
    CHECK(audio.track_volume(pocketxp::pal::AudioTrackKind::BGM) == 100);
    CHECK(audio.track_pitch(pocketxp::pal::AudioTrackKind::BGM) == 50);
    audio.set_volume(pocketxp::pal::AudioTrackKind::BGM, -10);
    audio.set_pitch(pocketxp::pal::AudioTrackKind::BGM, 400);
    CHECK(audio.track_volume(pocketxp::pal::AudioTrackKind::BGM) == 0);
    CHECK(audio.track_pitch(pocketxp::pal::AudioTrackKind::BGM) == 150);
    audio.stop(pocketxp::pal::AudioTrackKind::BGM);

    audio.shutdown();
}

void test_input_mappings_and_cadence() {
    using namespace pocketxp::input;

    // Bidirectional VK <-> scancode <-> symbol round-trip tests.
    const std::vector<std::uint32_t> required_vks = {
        vk::LButton, vk::RButton, vk::Back,   vk::Return, vk::Shift,  vk::Control,
        vk::Menu,    vk::Escape,  vk::Space,  vk::Left,   vk::Up,     vk::Right,
        vk::Down,    0x30,        0x35,       0x39,       0x41,       0x4D,
        0x5A,        vk::F1,      vk::F5,     vk::F8,     vk::F12,
    };
    for (std::uint32_t code : required_vks) {
        const std::string_view sym = vk_to_symbol(code);
        CHECK(!sym.empty());
        CHECK(symbol_to_vk(sym) == code);
        const std::uint32_t sc = vk_to_scancode(code);
        if (code != vk::LButton && code != vk::RButton) {
            CHECK(sc != 0);
            CHECK(scancode_to_vk(sc) == code);
            CHECK(symbol_to_scancode(sym) == sc);
        }
    }
    CHECK(symbol_to_vk("enter") == vk::Return);
    CHECK(symbol_to_vk("esc") == vk::Escape);

    // Authentic RGSS1 repeat cadence: frame 1, not 2..20, yes 21, not 22..26, yes 27.
    pocketxp::host::InputHeadless input;
    CHECK(input.init());
    input.set_button(pocketxp::pal::Button::C, true);
    for (int f = 1; f <= 30; ++f) {
        input.update();
        CHECK(input.press(pocketxp::pal::Button::C));
        CHECK(input.trigger(pocketxp::pal::Button::C) == (f == 1));
        const bool expected_rep = (f == 1 || f == 21 || f == 27);
        CHECK(input.repeat(pocketxp::pal::Button::C) == expected_rep);
    }
    input.set_button(pocketxp::pal::Button::C, false);
    input.update();
    CHECK(!input.press(pocketxp::pal::Button::C));
    CHECK(input.release(pocketxp::pal::Button::C));

    // Extended key checks & shift lookup (must not recurse when unpressed!).
    CHECK(!input.pressex(vk::Shift));
    CHECK(!input.pressex(vk::LShift));
    input.set_key(vk::LShift, true);
    input.advance_time_us(10000);
    input.update();
    CHECK(input.pressex(vk::LShift));
    CHECK(input.pressex(vk::Shift));
    CHECK(input.triggerex(vk::LShift));
    input.advance_time_us(25000);
    input.update();
    CHECK(input.time_us(vk::LShift) == 25000);
    input.set_key(vk::LShift, false);
    input.update();
    CHECK(input.releaseex(vk::LShift));
    CHECK(input.time_us(vk::LShift) == 0);

    // dir4 newest-wins and dir8 diagonals + opposite cancellation.
    input.set_button(pocketxp::pal::Button::Right, true);
    input.update();
    CHECK(input.dir4() == 6);
    CHECK(input.dir8() == 6);
    input.set_button(pocketxp::pal::Button::Up, true);
    input.update();
    CHECK(input.dir4() == 8);  // Up pressed more recently
    CHECK(input.dir8() == 9);  // Up-Right
    input.set_button(pocketxp::pal::Button::Left, true);
    input.update();
    CHECK(input.dir8() == 8);  // Left+Right cancel to vertical Up
    input.set_button(pocketxp::pal::Button::Left, false);
    input.set_button(pocketxp::pal::Button::Right, false);
    input.set_button(pocketxp::pal::Button::Up, false);
    input.update();
    CHECK(input.dir4() == 0);
    CHECK(input.dir8() == 0);

    input.shutdown();
}

void test_touch_to_mouse_and_text() {
    using namespace pocketxp::input;

    pocketxp::host::InputHeadless input;
    CHECK(input.init());
    input.set_virtual_resolution(640, 480);

    // Absolute mode scaling + RMB modifier.
    input.set_touch_mouse_mode(pocketxp::pal::TouchMouseMode::Absolute);
    input.set_touch(true, 160, 120, false);
    input.update();
    CHECK(input.mouse_in_window());
    CHECK(input.mouse_x() == 320);
    CHECK(input.mouse_y() == 240);
    CHECK(input.pointer().left_down);
    CHECK(!input.pointer().right_down);
    CHECK(input.pressex(vk::LButton));

    input.set_touch(true, 319, 239, true);
    input.update();
    CHECK(input.mouse_x() == 638);
    CHECK(input.mouse_y() == 478);
    CHECK(!input.pointer().left_down);
    CHECK(input.pointer().right_down);
    CHECK(input.pressex(vk::RButton));

    // Resize virtual screen to 512x384.
    input.set_touch(false, 0, 0, false);
    input.set_virtual_resolution(512, 384);
    input.set_touch(true, 160, 120, false);
    input.update();
    CHECK(input.mouse_x() == 256);
    CHECK(input.mouse_y() == 192);

    // Relative touchpad mode: drag moves cursor without tap click.
    input.set_touch(false, 0, 0, false);
    input.update();
    input.set_touch_mouse_mode(pocketxp::pal::TouchMouseMode::Relative);
    input.set_touch(true, 100, 100, false);
    input.advance_time_us(10000);
    input.update();
    input.set_touch(true, 110, 105, false);
    input.advance_time_us(20000);
    input.update();
    CHECK(input.mouse_x() == 276);  // 256 + 10*2
    CHECK(input.mouse_y() == 202);  // 192 + 5*2
    CHECK(!input.pointer().left_down);
    input.set_touch(false, 110, 105, false);
    input.advance_time_us(20000);
    input.update();
    CHECK(!input.pointer().left_down);  // drag must not emit tap click

    // Quick tap in Relative mode emits 1-frame left click pulse.
    input.set_touch(true, 50, 50, false);
    input.advance_time_us(10000);
    input.update();
    input.set_touch(false, 51, 50, false);
    input.advance_time_us(50000);
    input.update();
    CHECK(input.pointer().left_down);
    input.update();
    CHECK(!input.pointer().left_down);

    // Absolute mode clamps out-of-range touch coordinates to virtual bounds.
    input.set_touch(false, 0, 0, false);
    input.update();
    input.set_touch_mouse_mode(pocketxp::pal::TouchMouseMode::Absolute);
    input.set_virtual_resolution(640, 480);
    input.set_touch(true, -50, -50, false);
    input.update();
    CHECK(input.mouse_x() == 0 && input.mouse_y() == 0);
    input.set_touch(true, 999, 999, false);
    input.update();
    CHECK(input.mouse_x() == 638 && input.mouse_y() == 478);
    input.set_touch(true, 320, 240, false);
    input.update();
    CHECK(input.mouse_x() == 638 && input.mouse_y() == 478);

    // Relative mode clamps cursor drags to virtual bounds and ignores tiny panels.
    {
        pocketxp::host::InputHeadless rel;
        CHECK(rel.init());
        rel.set_virtual_resolution(640, 480);
        rel.set_touch_mouse_mode(pocketxp::pal::TouchMouseMode::Relative);
        rel.set_touch(true, 100, 100, false);
        rel.advance_time_us(10000);
        rel.update();
        rel.set_touch(true, 0, 0, false);
        rel.advance_time_us(10000);
        rel.update();
        CHECK(rel.mouse_x() == 0 && rel.mouse_y() == 0);  // negative drag clamps at 0
        rel.set_touch(true, 319, 239, false);
        rel.advance_time_us(10000);
        rel.update();
        CHECK(rel.mouse_x() == 638 && rel.mouse_y() == 478);  // touches right/bottom edge
        rel.set_touch(true, 200, 120, false);
        rel.advance_time_us(10000);
        rel.update();
        CHECK(rel.mouse_x() == 400 && rel.mouse_y() == 240);  // 638-238, 478-238
        // Second stroke accumulates past the virtual edge and clamps to width-1/height-1.
        rel.set_touch(false, 200, 120, false);
        rel.advance_time_us(10000);
        rel.update();
        rel.set_touch(true, 0, 0, false);
        rel.advance_time_us(10000);
        rel.update();
        rel.set_touch(true, 319, 239, false);
        rel.advance_time_us(10000);
        rel.update();
        CHECK(rel.mouse_x() == 639 && rel.mouse_y() == 479);
        rel.shutdown();

        pocketxp::host::InputHeadless tiny;
        CHECK(tiny.init());
        tiny.set_virtual_resolution(0, 0);
        tiny.set_touch_mouse_mode(pocketxp::pal::TouchMouseMode::Absolute);
        tiny.set_touch(true, 160, 120, false);
        tiny.update();
        CHECK(tiny.mouse_x() == 0 && tiny.mouse_y() == 0);
        tiny.shutdown();
    }

    // Scroll, clipboard, text_input, request_text_input, gets.
    input.set_scroll_v(3);
    input.update();
    CHECK(input.scroll_v() == 3);
    input.update();
    CHECK(input.scroll_v() == 0);

    input.set_clipboard("pocketxp-clip");
    CHECK(input.clipboard() == "pocketxp-clip");

    input.set_text_input(true);
    CHECK(input.text_input());
    input.queue_text_response("HelloWorld", true);
    std::string out_text;
    CHECK(input.request_text_input("Name", "", 5, out_text));
    CHECK(out_text == "Hello");
    CHECK(input.gets() == "Hello");
    CHECK(input.gets().empty());

    input.shutdown();
}

void test_adpcm_se_cache_headless() {
    pocketxp::host::AudioHeadless audio;
    CHECK(audio.init());

    pocketxp::pal::AdpcmStreamHeader hdr{};
    hdr.sample_rate = 22050;
    hdr.channels = 1;
    hdr.block_size = 64;
    hdr.total_samples = 112;  // 8 ADPCM frames = 64 bytes
    const std::vector<std::uint8_t> payload(64, 0);

    pocketxp::pal::AudioPlayParams params{};
    params.volume = 85;
    params.pitch = 105;
    params.cache_key = "audio/se/cursor";

    // Miss before first load.
    CHECK(!audio.is_se_cached("audio/se/cursor"));
    CHECK(!audio.play_cached_se("audio/se/cursor", params));
    CHECK(audio.cached_se_hit_count() == 0);

    // First play caches by key.
    CHECK(audio.play_adpcm_stream(pocketxp::pal::AudioTrackKind::SE, hdr,
                                  payload.data(), payload.size(), params));
    CHECK(audio.is_se_cached("audio/se/cursor"));
    CHECK(audio.cached_se_hit_count() == 0);

    // Subsequent keyed play hits cache without re-reading payload.
    CHECK(audio.play_cached_se("audio/se/cursor", params));
    CHECK(audio.cached_se_hit_count() == 1);
    CHECK(audio.active_path(pocketxp::pal::AudioTrackKind::SE) == "audio/se/cursor");
    CHECK(!audio.play_cached_se("audio/se/missing", params));
    CHECK(audio.cached_se_hit_count() == 1);

    // Clear evicts cached key.
    audio.clear_se_cache();
    CHECK(!audio.is_se_cached("audio/se/cursor"));
    CHECK(!audio.play_cached_se("audio/se/cursor", params));

    audio.shutdown();
}

void test_audio_me_bgm_ducking_edge_cases() {
    pocketxp::host::AudioHeadless audio;
    CHECK(audio.init());
    audio.register_virtual_stream("bgm/overworld", 44100, 88200, 0, 88200);
    audio.register_virtual_stream("bgm/town", 44100, 88200, 0, 88200);
    audio.register_virtual_stream("me/fanfare1", 44100, 44100, 0, 0);
    audio.register_virtual_stream("me/fanfare2", 44100, 22050, 0, 0);

    // 1. pause_all() + resume_all() while ME is ducking BGM must keep BGM ducked
    // until ME finishes, then automatically resume BGM from its exact saved sample.
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::BGM, "bgm/overworld", {100, 100, 0, 0, 0, {}}));
    audio.update(0.25);  // 11025 samples
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 11025);

    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::ME, "me/fanfare1", {100, 100, 0, 0, 0, {}}));
    CHECK(audio.is_bgm_ducked());
    audio.update(0.25);  // ME advances 11025, BGM stays at 11025
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::ME) == 11025);
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 11025);

    // Simulate 3DS lid sleep / HOME menu suspend & resume mid-ME.
    audio.pause_all();
    audio.update(1.0);  // Neither ME nor BGM advances while globally paused
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::ME) == 11025);
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 11025);
    audio.resume_all();
    CHECK(audio.is_bgm_ducked());  // BGM MUST stay ducked while ME still plays!
    audio.update(0.25);  // ME at 22050, BGM still at 11025
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::ME) == 22050);
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 11025);

    // 2. Back-to-back ME replacement keeps BGM ducked until the second ME ends.
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::ME, "me/fanfare2", {100, 100, 0, 0, 0, {}}));
    CHECK(audio.is_bgm_ducked());
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::ME) == 0);
    audio.update(0.25);  // ME2 at 11025, BGM still frozen at 11025
    CHECK(audio.is_bgm_ducked());
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 11025);
    audio.update(0.3);   // ME2 finishes -> BGM unducks cleanly
    CHECK(!audio.is_playing(pocketxp::pal::AudioTrackKind::ME));
    CHECK(!audio.is_bgm_ducked());
    audio.update(0.25);  // BGM resumes from 11025 -> 22050!
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 22050);

    // 3. Starting a new BGM while ME is actively playing starts it ducked at sample 0
    // until ME ends, then begins playing automatically.
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::ME, "me/fanfare2", {100, 100, 0, 0, 0, {}}));
    CHECK(audio.play_stream(pocketxp::pal::AudioTrackKind::BGM, "bgm/town", {90, 100, 0, 0, 0, {}}));
    CHECK(audio.is_bgm_ducked());
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 0);
    audio.update(0.25);
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 0);
    audio.update(0.3);   // ME finishes
    CHECK(!audio.is_bgm_ducked());
    audio.update(0.25);  // New BGM now advances
    CHECK(audio.position_samples(pocketxp::pal::AudioTrackKind::BGM) == 11025);
    CHECK(audio.active_path(pocketxp::pal::AudioTrackKind::BGM) == "bgm/town");

    // 4. Failed ME play does not corrupt playing BGM or ME state.
    CHECK(!audio.play_stream(pocketxp::pal::AudioTrackKind::ME, "me/does_not_exist.wav", {}));
    CHECK(!audio.is_bgm_ducked());
    CHECK(audio.is_playing(pocketxp::pal::AudioTrackKind::BGM));

    audio.shutdown();
}

void test_control_profile_presets_overrides_and_new3ds_bindings() {
    using namespace pocketxp::input;
    namespace fs = std::filesystem;

    // 1. Standard preset + New 3DS ZL / ZR / C-Stick defaults.
    const ControlProfile std_prof = ControlProfile::from_preset(ControlPreset::Standard);
    CHECK(std_prof.preset == ControlPreset::Standard);
    CHECK(std_prof.binding(PhysicalInput::A) == ControlAction::RgssC);
    CHECK(std_prof.binding(PhysicalInput::B) == ControlAction::RgssB);
    CHECK(std_prof.binding(PhysicalInput::X) == ControlAction::RgssA);
    CHECK(std_prof.binding(PhysicalInput::ZL) == ControlAction::SysToggleTurbo);
    CHECK(std_prof.binding(PhysicalInput::ZR) == ControlAction::RgssF5);
    CHECK(std_prof.binding(PhysicalInput::CStickUp) == ControlAction::RgssF6);
    CHECK(std_prof.binding(PhysicalInput::CStickDown) == ControlAction::RgssF7);
    CHECK(std_prof.binding(PhysicalInput::CStickLeft) == ControlAction::RgssY);
    CHECK(std_prof.binding(PhysicalInput::CStickRight) == ControlAction::RgssZ);

    // Evaluate New 3DS ZL (edge turbo toggle) + ZR (F5) + C-Stick Up (F6) + L (RMB mod).
    const std::uint32_t held_mask =
        physical_bit(PhysicalInput::ZL) | physical_bit(PhysicalInput::ZR) |
        physical_bit(PhysicalInput::CStickUp) | physical_bit(PhysicalInput::L);
    const std::uint32_t down_mask = physical_bit(PhysicalInput::ZL);
    const EvaluatedControls eval = evaluate_physical_controls(std_prof, held_mask, down_mask);
    CHECK(eval.toggle_turbo_triggered);
    CHECK(eval.button_down(pocketxp::pal::Button::F5));
    CHECK(eval.button_down(pocketxp::pal::Button::F6));
    CHECK(eval.button_down(pocketxp::pal::Button::L));
    CHECK(eval.right_click_held);

    // Holding ZL on subsequent frame does NOT re-trigger turbo toggle.
    const EvaluatedControls eval2 = evaluate_physical_controls(std_prof, held_mask, 0U);
    CHECK(!eval2.toggle_turbo_triggered);

    // 2. Built-in presets cycle & distinct bindings.
    CHECK(next_control_preset(ControlPreset::Standard) == ControlPreset::ActionRunOnB);
    CHECK(next_control_preset(ControlPreset::ActionRunOnB) == ControlPreset::LeftHanded);
    CHECK(next_control_preset(ControlPreset::LeftHanded) == ControlPreset::Standard);

    const ControlProfile run_b = ControlProfile::from_preset(ControlPreset::ActionRunOnB);
    CHECK(run_b.binding(PhysicalInput::B) == ControlAction::RgssA);  // Run/Shift
    CHECK(run_b.binding(PhysicalInput::Y) == ControlAction::RgssB);  // Cancel

    const ControlProfile lefty = ControlProfile::from_preset(ControlPreset::LeftHanded);
    CHECK(lefty.binding(PhysicalInput::L) == ControlAction::RgssC);
    CHECK(lefty.binding(PhysicalInput::X) == ControlAction::RgssUp);
    CHECK(lefty.binding(PhysicalInput::CStickRight) == ControlAction::RgssRight);

    // 3. INI serialization round-trip + global & per-game override precedence.
    std::error_code ec;
    const fs::path tmp_dir = fs::temp_directory_path(ec) / "pocketxp_control_profile_test";
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    const fs::path global_ini = tmp_dir / "controls.ini";
    const fs::path game_ini = tmp_dir / "game_controls.ini";

    ControlProfile custom_global = ControlProfile::from_preset(ControlPreset::ActionRunOnB);
    custom_global.circle_pad_deadzone = 52;
    custom_global.cstick_deadzone = 28;
    custom_global.cstick_scroll_enabled = true;
    CHECK(save_control_profile_file(global_ini.string(), custom_global));

    // Per-game override only tweaks ZR -> SYS_QUICKSAVE and C-Stick Left -> F9.
    {
        std::FILE* fp = std::fopen(game_ini.string().c_str(), "wb");
        CHECK(fp != nullptr);
        const char* override_txt =
            "# Per-game override\n"
            "zr = SYS_QUICKSAVE\n"
            "cstick_left = F9\n"
            "bogus_key = ignored_value\n";
        std::fwrite(override_txt, 1, std::strlen(override_txt), fp);
        std::fclose(fp);
    }

    const ControlProfile eff =
        load_effective_control_profile(global_ini.string(), game_ini.string());
    CHECK(eff.preset == ControlPreset::Custom);
    CHECK(eff.circle_pad_deadzone == 52);
    CHECK(eff.cstick_deadzone == 28);
    CHECK(eff.cstick_scroll_enabled);
    CHECK(eff.binding(PhysicalInput::B) == ControlAction::RgssA);  // Inherited from global ActionRunOnB
    CHECK(eff.binding(PhysicalInput::ZR) == ControlAction::SysQuickSave);  // Overridden per-game
    CHECK(eff.binding(PhysicalInput::CStickLeft) == ControlAction::RgssF9);  // Overridden per-game

    const EvaluatedControls eval_game = evaluate_physical_controls(
        eff,
        physical_bit(PhysicalInput::ZR) | physical_bit(PhysicalInput::CStickLeft) |
            physical_bit(PhysicalInput::CStickDown),
        physical_bit(PhysicalInput::ZR));
    CHECK(eval_game.quick_save_triggered);
    CHECK(eval_game.button_down(pocketxp::pal::Button::F9));
    CHECK(eval_game.scroll_v_dir == -1);

    // 4. Malformed INI never crashes and clamps deadzones safely.
    ControlProfile malformed = ControlProfile::from_preset(ControlPreset::Standard);
    parse_control_profile_ini(
        "preset = invalid_preset\n"
        "circle_pad_deadzone = 9999\n"
        "cstick_deadzone = -500\n"
        "a = NOT_AN_ACTION\n"
        "===\n",
        malformed);
    CHECK(malformed.circle_pad_deadzone == 140);
    CHECK(malformed.cstick_deadzone == 5);
    CHECK(malformed.binding(PhysicalInput::A) == ControlAction::RgssC);

    fs::remove_all(tmp_dir, ec);
}

}  // namespace

int main() {
    test_wav_decoder();
    test_ogg_loop_tags();
    test_adpcm_round_trip_and_streaming();
    test_headless_audio_state_machine();
    test_audio_me_bgm_ducking_edge_cases();
    test_adpcm_se_cache_headless();
    test_input_mappings_and_cadence();
    test_touch_to_mouse_and_text();
    test_control_profile_presets_overrides_and_new3ds_bindings();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED: %d check(s) failed\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("PASS: test_audio_input (all checks passed)\n");
    return EXIT_SUCCESS;
}
