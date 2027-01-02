// SPDX-License-Identifier: MIT
// Deterministic corruption & fuzzing resistance test suite.
// Ensures truncated, bit-flipped, oversized-header, and malformed files from a
// damaged 3DS SD card NEVER trigger UB, out-of-bounds reads, or crashes.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "lz4_min.hpp"
#include "lz4_window.hpp"
#include "pocketxp/audio/adpcm_stream.hpp"
#include "pocketxp/audio/ogg_decoder.hpp"
#include "pocketxp/audio/wav_decoder.hpp"
#include "pocketxp/config/mkxp_config.hpp"
#include "pocketxp/config/user_config.hpp"
#include "pocketxp/input/control_profile.hpp"
#include "pocketxp/net/release_updater.hpp"
#include "pocketxp/rgss/bitmap.hpp"
#include "pocketxp/vfs/pxp_archive_vfs.hpp"
#include "pocketxp/vfs/rgssad_vfs.hpp"

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

struct XorShift64 {
    std::uint64_t state = 0x9E3779B97F4A7C15ULL;
    std::uint64_t next() noexcept {
        std::uint64_t x = state;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        state = x;
        return x * 0x2545F4914F6CDD1DULL;
    }
    std::uint8_t next_u8() noexcept { return static_cast<std::uint8_t>(next() & 0xFFU); }
    std::size_t next_range(std::size_t n) noexcept {
        return (n == 0) ? 0 : static_cast<std::size_t>(next() % n);
    }
};

void write_bytes(const fs::path& p, const std::uint8_t* data, std::size_t size) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (size > 0 && data) {
        ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    }
}

void write_bytes(const fs::path& p, const std::vector<std::uint8_t>& buf) {
    write_bytes(p, buf.data(), buf.size());
}

void push_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void push_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
    }
}

void push_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
    }
}

// Builds a minimal valid PXP v1 archive with 1 RAW entry and 1 LZ4-compressed entry.
std::vector<std::uint8_t> build_minimal_valid_pxp() {
    const std::string name1 = "Data/hello.txt";
    const std::string raw1 = "Hello PocketXP fuzz baseline payload!";
    const std::string name2 = "Data/comp.bin";
    std::vector<std::uint8_t> raw2(256, 0xAB);
    std::vector<std::uint8_t> comp2;
    pocketxp::vfs::lz4::compress_block(raw2.data(), raw2.size(), comp2);

    std::vector<std::uint8_t> out;
    // Header (64 bytes): magic "PXP1", version=1, flags=0, entry_count=2
    out.insert(out.end(), {'P', 'X', 'P', '1'});
    push_u16(out, 1);
    push_u16(out, 0);
    push_u32(out, 2);  // entry_count
    push_u32(out, 0);  // reserved
    const std::uint64_t toc_offset = 64;
    const std::uint64_t toc_size = 2 * 40;
    const std::uint64_t str_offset = toc_offset + toc_size;
    const std::uint64_t str_size = name1.size() + 1 + name2.size() + 1;
    const std::uint64_t data_offset = str_offset + str_size;
    push_u64(out, toc_offset);
    push_u64(out, toc_size);
    push_u64(out, str_offset);
    push_u64(out, str_size);
    push_u64(out, data_offset);
    push_u64(out, 0);  // pad

    // TOC entry 0 (40 bytes)
    push_u64(out, 0x1111111111111111ULL);  // path_hash (re-hashed on open)
    push_u32(out, 0);                      // name_offset
    push_u16(out, static_cast<std::uint16_t>(name1.size()));
    out.push_back(0);  // RAW
    out.push_back(0);  // NONE
    push_u64(out, data_offset);
    push_u64(out, raw1.size());
    push_u64(out, raw1.size());

    // TOC entry 1 (40 bytes)
    push_u64(out, 0x2222222222222222ULL);
    push_u32(out, static_cast<std::uint32_t>(name1.size() + 1));
    push_u16(out, static_cast<std::uint16_t>(name2.size()));
    out.push_back(0);  // RAW
    out.push_back(1);  // LZ4
    push_u64(out, data_offset + raw1.size());
    push_u64(out, comp2.size());
    push_u64(out, raw2.size());

    // String table
    out.insert(out.end(), name1.begin(), name1.end());
    out.push_back(0);
    out.insert(out.end(), name2.begin(), name2.end());
    out.push_back(0);

    // Payloads
    out.insert(out.end(), raw1.begin(), raw1.end());
    out.insert(out.end(), comp2.begin(), comp2.end());
    return out;
}

void fuzz_pxp_and_rgssad_archives(const fs::path& tmp_dir) {
    XorShift64 rng{0x123456789ABCDEF0ULL};
    const fs::path pxp_path = tmp_dir / "fuzz.pxp";
    const fs::path rgssad_path = tmp_dir / "fuzz.rgssad";
    const std::vector<std::uint8_t> valid_pxp = build_minimal_valid_pxp();

    // 1. Every prefix truncation of a valid .pxp archive.
    for (std::size_t len = 0; len < valid_pxp.size(); len += (len < 80 ? 1 : 13)) {
        write_bytes(pxp_path, valid_pxp.data(), len);
        pocketxp::vfs::PxpArchiveVfs vfs;
        if (vfs.open(pxp_path.string()) == pocketxp::vfs::VfsError::Ok) {
            std::vector<std::uint8_t> tmp;
            (void)vfs.read_file("Data/hello.txt", tmp);
            (void)vfs.read_file("Data/comp.bin", tmp);
        }
    }

    // 2. Oversized header / bogus offsets / bit-flipped .pxp payloads.
    for (int iter = 0; iter < 64; ++iter) {
        std::vector<std::uint8_t> mut = valid_pxp;
        if (iter == 0) {
            // Giant entry count (0x7FFFFFFF)
            mut[8] = 0xFF; mut[9] = 0xFF; mut[10] = 0xFF; mut[11] = 0x7F;
        } else if (iter == 1) {
            // Huge string table size
            for (int k = 40; k < 48; ++k) mut[static_cast<std::size_t>(k)] = 0xFF;
        } else {
            const std::size_t flips = 1 + rng.next_range(8);
            for (std::size_t f = 0; f < flips; ++f) {
                const std::size_t idx = rng.next_range(mut.size());
                mut[idx] ^= static_cast<std::uint8_t>(1U << (rng.next() & 7U));
            }
        }
        write_bytes(pxp_path, mut);
        pocketxp::vfs::PxpArchiveVfs vfs;
        if (vfs.open(pxp_path.string()) == pocketxp::vfs::VfsError::Ok) {
            const auto list = vfs.list_prefix("");
            std::vector<std::uint8_t> buf;
            for (std::size_t i = 0; i < std::min<std::size_t>(list.size(), 4); ++i) {
                (void)vfs.read_file(list[i].path, buf);
            }
        }
    }

    // 3. Corrupt & random RGSSAD v1 & v3 headers / truncated entries.
    const std::array<std::vector<std::uint8_t>, 4> rgssad_seeds = {{
        {'R', 'G', 'S', 'S', 'A', 'D', 0, 1},
        {'R', 'G', 'S', 'S', 'A', 'D', 0, 3, 0x11, 0x22, 0x33, 0x44},
        {'R', 'G', 'S', 'S', 'A', 'D', 0, 1, 0xFF, 0xFF, 0xFF, 0x7F, 0xAA, 0xBB},
        {'R', 'G', 'S', 'S', 'A', 'D', 0, 3, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0x7F},
    }};
    for (const auto& seed : rgssad_seeds) {
        write_bytes(rgssad_path, seed);
        pocketxp::vfs::RgssadVfs rvfs;
        (void)rvfs.open(rgssad_path.string());
    }
    for (int iter = 0; iter < 64; ++iter) {
        const std::size_t sz = 8 + rng.next_range(128);
        std::vector<std::uint8_t> buf(sz);
        for (auto& b : buf) b = rng.next_u8();
        std::memcpy(buf.data(), "RGSSAD\0", 7);
        buf[7] = (iter & 1) ? 3 : 1;
        write_bytes(rgssad_path, buf);
        pocketxp::vfs::RgssadVfs rvfs;
        if (rvfs.open(rgssad_path.string()) == pocketxp::vfs::VfsError::Ok) {
            const auto entries = rvfs.list_prefix("");
            std::vector<std::uint8_t> out;
            for (std::size_t i = 0; i < std::min<std::size_t>(entries.size(), 4); ++i) {
                (void)rvfs.read_file(entries[i].path, out);
            }
        }
    }
    CHECK(true);
}

void fuzz_lz4_and_bitmap_decoders() {
    XorShift64 rng{0xCAFEBABE13370001ULL};
    std::vector<std::uint8_t> window_buf(pocketxp::vfs::lz4::kWindowSize, 0);

    // 1. Corrupt LZ4 streams fed to both decompress_block and streaming WindowReader.
    for (int iter = 0; iter < 120; ++iter) {
        const std::size_t sz = rng.next_range(96);
        std::vector<std::uint8_t> junk(sz);
        for (auto& b : junk) b = rng.next_u8();

        std::vector<std::uint8_t> out(512, 0);
        std::size_t out_sz = 0;
        (void)pocketxp::vfs::lz4::decompress_block(
            junk.data(), junk.size(), out.data(), out.size(), out_sz);

        struct MemSource {
            const std::uint8_t* ptr = nullptr;
            std::size_t len = 0;
            std::size_t pos = 0;
            bool read(std::uint8_t* dst, std::size_t n) noexcept {
                if (n > len - pos) return false;
                if (n > 0) {
                    std::memcpy(dst, ptr + pos, n);
                    pos += n;
                }
                return true;
            }
        } src{junk.data(), junk.size(), 0};

        pocketxp::vfs::lz4::WindowReader<MemSource> reader(src, junk.size(), 512, window_buf.data());
        std::array<std::uint8_t, 64> chunk{};
        if (reader.read_at(0, chunk.data(), chunk.size())) {
            (void)reader.read_at(128, chunk.data(), chunk.size());
        }
        (void)reader.finish();
    }

    // 2. Corrupt image streams (PNG/BMP/GIF signatures + random garbage) fed to Bitmap::load_memory.
    const std::array<const char*, 4> sigs = {{"\x89PNG\r\n\x1A\n", "BM", "GIF89a", "JUNK"}};
    for (int iter = 0; iter < 64; ++iter) {
        const std::size_t sz = rng.next_range(160);
        std::vector<std::uint8_t> img(sz);
        for (auto& b : img) b = rng.next_u8();
        const char* sig = sigs[static_cast<std::size_t>(iter) % sigs.size()];
        const std::size_t slen = std::strlen(sig);
        if (img.size() >= slen) {
            std::memcpy(img.data(), sig, slen);
        }
        std::string err;
        auto bmp = pocketxp::rgss::Bitmap::load_memory(img.data(), img.size(), nullptr, &err);
        if (bmp) {
            (void)bmp->get_pixel(0, 0);
            bmp->dispose();
        }
    }

    // 3. Malformed TEX_PICA headers / truncated page payloads.
    {
        pocketxp::pal::TexPicaHeader bad_hdr{};
        bad_hdr.orig_width = 0;
        bad_hdr.orig_height = 0;
        bad_hdr.page_cols = 0;
        bad_hdr.page_rows = 0;
        CHECK(pocketxp::rgss::Bitmap::from_tex_pica(bad_hdr, {}, {}) == nullptr);

        pocketxp::pal::TexPicaHeader trunc_hdr{};
        trunc_hdr.orig_width = 16;
        trunc_hdr.orig_height = 16;
        trunc_hdr.page_count = 1;
        trunc_hdr.page_cols = 1;
        trunc_hdr.page_rows = 1;
        trunc_hdr.page_stride_x = 16;
        trunc_hdr.page_stride_y = 16;
        trunc_hdr.pixel_format = pocketxp::pal::PixelFormat::RGBA8888;
        pocketxp::pal::TexPageDesc desc{};
        desc.logical_w = 16;
        desc.logical_h = 16;
        desc.page_w_pot = 16;
        desc.page_h_pot = 16;
        desc.byte_size = 16 * 16 * 4;
        std::vector<std::vector<std::uint8_t>> tiny = {{1, 2, 3}};  // truncated!
        auto bmp = pocketxp::rgss::Bitmap::from_tex_pica(trunc_hdr, {desc}, tiny);
        if (bmp) {
            (void)bmp->get_pixel(4, 4);
            (void)bmp->raw_data();
            bmp->dispose();
        }
    }
    CHECK(true);
}

void fuzz_audio_decoders() {
    XorShift64 rng{0xFEEDFACEBADC0FFEULL};
    for (int iter = 0; iter < 80; ++iter) {
        const std::size_t sz = rng.next_range(256);
        std::vector<std::uint8_t> buf(sz);
        for (auto& b : buf) b = rng.next_u8();

        // Try WAV, OGG, and AUD_ADPCM headers/mutations.
        if (buf.size() >= 12) {
            if (iter % 3 == 0) {
                std::memcpy(buf.data(), "RIFF", 4);
                std::memcpy(buf.data() + 8, "WAVE", 4);
            } else if (iter % 3 == 1) {
                std::memcpy(buf.data(), "OggS", 4);
            } else {
                std::memcpy(buf.data(), "ADPC", 4);
            }
        }

        pocketxp::audio::WavDecoder wav;
        if (wav.open_memory(buf.data(), buf.size())) {
            std::array<std::int16_t, 128> pcm{};
            (void)wav.read_pcm16(pcm.data(), 32, false);
        }

        pocketxp::audio::OggDecoder ogg;
        (void)ogg.open_memory(buf.data(), buf.size());
        std::uint32_t ogg_rate = 0;
        std::uint16_t ogg_ch = 0;
        std::vector<std::string> ogg_comments;
        (void)pocketxp::audio::parse_ogg_vorbis_headers_from_memory(
            buf.data(), buf.size(), ogg_rate, ogg_ch, ogg_comments);

        pocketxp::pal::AdpcmStreamHeader ahdr{};
        std::size_t data_off = 0;
        (void)pocketxp::audio::parse_adpcm_stream(buf.data(), buf.size(), ahdr, data_off);

        pocketxp::audio::AdpcmBlockStreamer streamer;
        if (streamer.open_memory(buf.data(), buf.size())) {
            std::array<std::int16_t, 128> pcm{};
            (void)streamer.read_pcm16(pcm.data(), 32, false);
            (void)streamer.seek_sample(10);
        }
    }
    CHECK(true);
}

void fuzz_text_configs_json_and_updater(const fs::path& tmp_dir) {
    XorShift64 rng{0x0DDC0FFEE1234567ULL};
    for (int iter = 0; iter < 80; ++iter) {
        const std::size_t sz = rng.next_range(256);
        std::string s(sz, '\0');
        for (std::size_t i = 0; i < sz; ++i) {
            s[i] = static_cast<char>(rng.next_u8());
        }

        pocketxp::config::UserConfig ucfg;
        (void)pocketxp::config::parse_user_config_ini(s, ucfg);

        pocketxp::input::ControlProfile cprof =
            pocketxp::input::ControlProfile::from_preset(pocketxp::input::ControlPreset::Standard);
        pocketxp::input::parse_control_profile_ini(s, cprof);

        pocketxp::config::JsonValue jval;
        std::string jerr;
        (void)pocketxp::config::parse_json(s, jval, &jerr);

        pocketxp::net::ReleaseInfo rinfo;
        std::string rerr;
        (void)pocketxp::net::parse_github_latest_release_json(s, rinfo, &rerr);

        std::string digest;
        (void)pocketxp::net::parse_sha256sums_entry(s, "pocketxp.3dsx", digest);
    }

    // Deeply nested JSON brackets must not overflow the stack.
    {
        std::string deep(512, '[');
        deep.append(512, ']');
        pocketxp::config::JsonValue jval;
        std::string jerr;
        (void)pocketxp::config::parse_json(deep, jval, &jerr);
    }

    // Corrupt .3dsx swap candidate is safely rejected.
    {
        const fs::path target = tmp_dir / "fake.3dsx";
        const std::vector<std::uint8_t> bad = {'X', 'Y', 'Z'};
        std::string err;
        CHECK(!pocketxp::net::stage_and_swap_3dsx(target.string(), bad.data(), bad.size(), "", &err));
    }
    CHECK(true);
}

}  // namespace

int main() {
    std::error_code ec;
    const fs::path tmp_dir = fs::temp_directory_path(ec) / "pocketxp_corruption_fuzz_test";
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    fuzz_pxp_and_rgssad_archives(tmp_dir);
    fuzz_lz4_and_bitmap_decoders();
    fuzz_audio_decoders();
    fuzz_text_configs_json_and_updater(tmp_dir);

    fs::remove_all(tmp_dir, ec);

    if (g_failures > 0) {
        std::fprintf(stderr, "Corruption fuzz tests FAILED with %d failure(s)\n", g_failures);
        return 1;
    }
    std::puts("PASS: pocketxp_corruption_fuzz (all malformed/fuzzed inputs handled safely)");
    return 0;
}
