// SPDX-License-Identifier: MIT
// Synthetic, self-contained unit tests for the PocketXP VFS subsystem.
// Every archive/directory fixture is generated programmatically at runtime.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "lz4_min.hpp"
#include "lz4_window.hpp"
#include "pocketxp/vfs/composite_vfs.hpp"
#include "pocketxp/vfs/loose_dir_vfs.hpp"
#include "pocketxp/vfs/pxp_archive_vfs.hpp"
#include "pocketxp/vfs/rgssad_vfs.hpp"
#include "pocketxp/vfs/vfs.hpp"

namespace {

using namespace pocketxp::vfs;
using Bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;

int g_failures = 0;
int g_checks = 0;

void check_impl(bool condition, const char* expr, const char* message, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        if (message != nullptr && message[0] != '\0') {
            std::fprintf(stderr, "FAIL line %d: %s (%s)\n", line, message, expr);
        } else {
            std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        }
    }
}

#define CHECK(expr) check_impl((expr), #expr, "", __LINE__)
#define CHECK_MSG(expr, msg) check_impl((expr), #expr, (msg), __LINE__)

// ---------------------------------------------------------------------------
// Byte helpers and synthetic fixtures
// ---------------------------------------------------------------------------

Bytes bytes_of(const std::string& text) { return Bytes(text.begin(), text.end()); }

Bytes pattern_bytes(std::size_t n, std::uint32_t seed) {
    Bytes out(n);
    std::uint32_t x = seed == 0 ? 0x12345678u : seed;
    for (std::size_t i = 0; i < n; ++i) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        out[i] = static_cast<std::uint8_t>(x & 0xFFu);
    }
    return out;
}

void put_u16(Bytes& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void put_u32(Bytes& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
    }
}

void set_u16(Bytes& out, std::size_t off, std::uint16_t v) {
    out[off] = static_cast<std::uint8_t>(v & 0xFFu);
    out[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

void set_u32(Bytes& out, std::size_t off, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out[off + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
    }
}

void set_u64(Bytes& out, std::size_t off, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out[off + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
    }
}

std::uint32_t get_u32(const Bytes& in, std::size_t off) {
    return static_cast<std::uint32_t>(in[off]) |
           (static_cast<std::uint32_t>(in[off + 1]) << 8) |
           (static_cast<std::uint32_t>(in[off + 2]) << 16) |
           (static_cast<std::uint32_t>(in[off + 3]) << 24);
}

std::uint64_t get_u64(const Bytes& in, std::size_t off) {
    return static_cast<std::uint64_t>(get_u32(in, off)) |
           (static_cast<std::uint64_t>(get_u32(in, off + 4)) << 32);
}

std::uint64_t align64(std::uint64_t v) { return (v + 63u) & ~std::uint64_t(63u); }

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string& name) {
        static int counter = 0;
        ++counter;
        path = fs::temp_directory_path() /
               ("pocketxp_vfs_test_" + name + "_" + std::to_string(counter));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void write_bytes(const fs::path& p, const Bytes& data) {
    std::error_code ec;
    if (!p.parent_path().empty()) {
        fs::create_directories(p.parent_path(), ec);
    }
    std::FILE* f = std::fopen(p.string().c_str(), "wb");
    CHECK(f != nullptr);
    if (f == nullptr) {
        return;
    }
    if (!data.empty()) {
        const std::size_t written = std::fwrite(data.data(), 1, data.size(), f);
        CHECK(written == data.size());
    }
    std::fclose(f);
}

// --- RGSSAD fixture builder (implements the documented encryption) ---------

std::uint32_t rgssad_advance(std::uint32_t& key) {
    const std::uint32_t old = key;
    key = key * 7u + 3u;
    return old;
}

void rgssad_xor_stream(Bytes& data, std::uint32_t key) {
    std::size_t i = 0;
    while (i < data.size()) {
        const std::uint32_t word = rgssad_advance(key);
        for (int b = 0; b < 4 && i < data.size(); ++b, ++i) {
            data[i] ^= static_cast<std::uint8_t>((word >> (8 * b)) & 0xFFu);
        }
    }
}

struct RgssadSpec {
    std::string name;
    Bytes data;
};

Bytes build_rgssad(std::uint8_t version, const std::vector<RgssadSpec>& entries) {
    Bytes out;
    out.push_back('R');
    out.push_back('G');
    out.push_back('S');
    out.push_back('S');
    out.push_back('A');
    out.push_back('D');
    out.push_back(0x00);
    out.push_back(version);

    std::uint32_t key = 0xDEADCAFEu;
    for (const RgssadSpec& entry : entries) {
        put_u32(out, static_cast<std::uint32_t>(entry.name.size()) ^ rgssad_advance(key));
        for (char c : entry.name) {
            const std::uint8_t mask = static_cast<std::uint8_t>(rgssad_advance(key) & 0xFFu);
            out.push_back(static_cast<std::uint8_t>(c) ^ mask);
        }
        put_u32(out, static_cast<std::uint32_t>(entry.data.size()) ^ rgssad_advance(key));
        Bytes encrypted = entry.data;
        rgssad_xor_stream(encrypted, key);
        out.insert(out.end(), encrypted.begin(), encrypted.end());
    }
    return out;
}

struct Rgssad3Spec {
    std::string name;
    Bytes data;
    std::uint32_t entry_key = 0;
};

// Builds a real-layout RGSS3A (version 3) archive: random-access entry table
// obfuscated with base_key = raw_key * 9 + 3, terminated by offset == 0.
Bytes build_rgss3a(std::uint32_t raw_key, const std::vector<Rgssad3Spec>& entries) {
    const std::uint32_t base_key = raw_key * 9u + 3u;
    Bytes out = {'R', 'G', 'S', 'S', 'A', 'D', 0x00, 3};
    put_u32(out, raw_key);

    std::uint64_t table_size = 4;  // terminator
    for (const Rgssad3Spec& e : entries) {
        table_size += 16 + e.name.size();
    }
    std::uint64_t data_pos = out.size() + table_size;

    std::vector<std::uint64_t> offsets;
    for (const Rgssad3Spec& e : entries) {
        offsets.push_back(data_pos);
        put_u32(out, static_cast<std::uint32_t>(data_pos) ^ base_key);
        put_u32(out, static_cast<std::uint32_t>(e.data.size()) ^ base_key);
        put_u32(out, e.entry_key ^ base_key);
        put_u32(out, static_cast<std::uint32_t>(e.name.size()) ^ base_key);
        for (std::size_t i = 0; i < e.name.size(); ++i) {
            const std::uint8_t kb = static_cast<std::uint8_t>((base_key >> (8 * (i % 4))) & 0xFFu);
            out.push_back(static_cast<std::uint8_t>(e.name[i]) ^ kb);
        }
        data_pos += e.data.size();
    }
    put_u32(out, 0u ^ base_key);  // terminator: decoded offset == 0
    for (const Rgssad3Spec& e : entries) {
        Bytes encrypted = e.data;
        rgssad_xor_stream(encrypted, e.entry_key);
        out.insert(out.end(), encrypted.begin(), encrypted.end());
    }
    return out;
}

// --- PXP fixture builder ---------------------------------------------------

struct PxpSpec {
    std::string path;
    Bytes payload;
    VfsAssetType asset_type = VfsAssetType::Raw;
    VfsCompression compression = VfsCompression::None;
    std::uint16_t flags = 0;
    bool override_hash = false;
    std::uint64_t hash_override = 0;
};

Bytes build_pxp(std::vector<PxpSpec> specs, bool sort_by_hash = true) {
    struct Built {
        std::string norm_path;
        Bytes payload;
        Bytes stored;
        std::uint64_t hash = 0;
        std::uint64_t data_offset = 0;
        VfsAssetType asset_type = VfsAssetType::Raw;
        VfsCompression compression = VfsCompression::None;
        std::uint16_t flags = 0;
    };

    std::vector<Built> built;
    built.reserve(specs.size());
    for (const PxpSpec& spec : specs) {
        Built e;
        CHECK_MSG(normalize_vfs_path(spec.path, e.norm_path), "fixture path must normalize");
        e.payload = spec.payload;
        e.asset_type = spec.asset_type;
        e.compression = spec.compression;
        e.flags = spec.flags;
        if (spec.compression == VfsCompression::Lz4) {
            const bool ok = lz4::compress_block(spec.payload.data(), spec.payload.size(), e.stored);
            CHECK_MSG(ok, "fixture LZ4 compression failed");
        } else {
            e.stored = spec.payload;
        }
        e.hash = spec.override_hash ? spec.hash_override : fnv1a_64(e.norm_path);
        built.push_back(std::move(e));
    }
    if (sort_by_hash) {
        std::stable_sort(built.begin(), built.end(),
                         [](const Built& a, const Built& b) { return a.hash < b.hash; });
    }

    const std::uint64_t index_offset = 64;
    const std::uint64_t index_size = static_cast<std::uint64_t>(built.size()) * 32u;
    const std::uint64_t strings_offset = index_offset + index_size;
    std::string strings;
    std::vector<std::uint32_t> name_offsets;
    name_offsets.reserve(built.size());
    for (const Built& e : built) {
        name_offsets.push_back(static_cast<std::uint32_t>(strings.size()));
        strings += e.norm_path;
        strings.push_back('\0');
    }
    const std::uint64_t strings_size = strings.size();

    std::uint64_t pos = align64(strings_offset + strings_size);
    for (Built& e : built) {
        pos = align64(pos);
        e.data_offset = pos;
        pos += e.stored.size();
    }
    const std::size_t total_size = static_cast<std::size_t>(pos);
    Bytes out(total_size, 0);

    out[0] = 'P';
    out[1] = 'X';
    out[2] = 'P';
    out[3] = '1';
    set_u16(out, 4, 1);  // version_major
    set_u16(out, 6, 0);  // version_minor
    set_u32(out, 8, 0);  // flags
    set_u32(out, 12, static_cast<std::uint32_t>(built.size()));
    set_u64(out, 16, index_offset);
    set_u64(out, 24, strings_offset);
    set_u64(out, 32, strings_size);

    for (std::size_t i = 0; i < built.size(); ++i) {
        const Built& e = built[i];
        const std::size_t rec = static_cast<std::size_t>(index_offset + i * 32u);
        set_u64(out, rec + 0, e.hash);
        set_u64(out, rec + 8, e.data_offset);
        set_u32(out, rec + 16, static_cast<std::uint32_t>(e.stored.size()));
        set_u32(out, rec + 20, static_cast<std::uint32_t>(e.payload.size()));
        set_u32(out, rec + 24, name_offsets[i]);
        out[rec + 28] = static_cast<std::uint8_t>(e.asset_type);
        out[rec + 29] = static_cast<std::uint8_t>(e.compression);
        set_u16(out, rec + 30, e.flags);
    }
    if (!strings.empty()) {
        std::memcpy(out.data() + strings_offset, strings.data(), strings.size());
    }
    for (const Built& e : built) {
        if (!e.stored.empty()) {
            std::memcpy(out.data() + e.data_offset, e.stored.data(), e.stored.size());
        }
    }
    return out;
}

struct TexPageSpec {
    std::uint16_t page_w_pot = 0;
    std::uint16_t page_h_pot = 0;
    std::uint16_t logical_w = 0;
    std::uint16_t logical_h = 0;
    Bytes texels;
};

Bytes build_tex_pica(std::uint16_t orig_w, std::uint16_t orig_h, std::uint8_t pixel_format,
                     const std::vector<TexPageSpec>& pages) {
    constexpr std::uint16_t kStride = 1024;
    const std::uint16_t page_cols =
        orig_w == 0 ? 0 : static_cast<std::uint16_t>((static_cast<std::uint32_t>(orig_w) + kStride - 1u) / kStride);
    const std::uint16_t page_rows =
        orig_h == 0 ? 0 : static_cast<std::uint16_t>((static_cast<std::uint32_t>(orig_h) + kStride - 1u) / kStride);
    Bytes out;
    put_u16(out, orig_w);
    put_u16(out, orig_h);
    put_u16(out, static_cast<std::uint16_t>(pages.size()));
    put_u16(out, page_cols);
    put_u16(out, page_rows);
    put_u16(out, kStride);
    put_u16(out, kStride);
    out.push_back(pixel_format);
    out.push_back(0x01);  // row_order_top_to_bottom
    for (const TexPageSpec& page : pages) {
        put_u16(out, page.page_w_pot);
        put_u16(out, page.page_h_pot);
        put_u16(out, page.logical_w);
        put_u16(out, page.logical_h);
        put_u32(out, static_cast<std::uint32_t>(page.texels.size()));
        out.insert(out.end(), page.texels.begin(), page.texels.end());
    }
    return out;
}

struct AudSpec {
    std::uint32_t sample_rate = 32768;
    std::uint8_t channels = 2;
    std::uint8_t flags = 1;
    std::uint32_t total_samples = 44100;
    std::uint32_t loop_start = 1000;
    std::uint32_t loop_length = 30000;
    std::vector<std::vector<std::int16_t>> coefficients;
    std::vector<std::int16_t> initial_predictor;
    std::vector<std::uint16_t> initial_scale;
    Bytes frames;
};

Bytes build_aud_adpcm(const AudSpec& spec) {
    Bytes out;
    put_u32(out, spec.sample_rate);
    out.push_back(spec.channels);
    out.push_back(spec.flags);
    put_u32(out, spec.total_samples);
    put_u32(out, spec.loop_start);
    put_u32(out, spec.loop_length);
    for (std::uint8_t ch = 0; ch < spec.channels; ++ch) {
        for (int i = 0; i < 16; ++i) {
            put_u16(out, static_cast<std::uint16_t>(spec.coefficients[ch][i]));
        }
        put_u16(out, static_cast<std::uint16_t>(spec.initial_predictor[ch]));
        put_u16(out, spec.initial_scale[ch]);
    }
    out.insert(out.end(), spec.frames.begin(), spec.frames.end());
    return out;
}

// ---------------------------------------------------------------------------
// Path helpers & hashing
// ---------------------------------------------------------------------------

void test_path_helpers() {
    std::string out;
    CHECK(normalize_vfs_path("Graphics\\Tilesets\\Overworld.PNG", out));
    CHECK(out == "graphics/tilesets/overworld.png");
    CHECK(normalize_vfs_path("/Data//Foo/./Bar.txt", out));
    CHECK(out == "data/foo/bar.txt");
    CHECK(normalize_vfs_path("./a/./b", out));
    CHECK(out == "a/b");
    CHECK(normalize_vfs_path("A\\B/", out));
    CHECK(out == "a/b");
    CHECK(normalize_vfs_path("///one", out));
    CHECK(out == "one");

    CHECK(!normalize_vfs_path("", out));
    CHECK(!normalize_vfs_path(".", out));
    CHECK(!normalize_vfs_path("./", out));
    CHECK(!normalize_vfs_path("..", out));
    CHECK(!normalize_vfs_path("a/../b", out));
    CHECK(!normalize_vfs_path("a\\..\\b", out));
    CHECK(!normalize_vfs_path("a/b/..", out));
    CHECK(!normalize_vfs_path("/../x", out));
    CHECK(!normalize_vfs_path(std::string("a\0b", 3), out));

    CHECK(normalize_vfs_extension("PNG") == ".png");
    CHECK(normalize_vfs_extension(".JPG") == ".jpg");
    CHECK(normalize_vfs_extension("ogg") == ".ogg");
    CHECK(normalize_vfs_extension("") == "");
    CHECK(normalize_vfs_extension(".") == "");
    CHECK(normalize_vfs_extension("..") == "");
    CHECK(normalize_vfs_extension("a/b") == "");
    CHECK(normalize_vfs_extension("a\\b") == "");

    CHECK(fnv1a_64("") == 14695981039346656037ULL);
    CHECK(fnv1a_64(std::string("a")) == 0xaf63dc4c8601ec8cULL);
    CHECK(fnv1a_64(std::string("foobar")) == 0x85944171f73967e8ULL);
    const char raw[] = "foobar";
    CHECK(fnv1a_64(raw, 6) == fnv1a_64(std::string("foobar")));

    CHECK(std::strcmp(vfs_error_string(VfsError::Ok), "ok") == 0);
    CHECK(vfs_error_string(VfsError::NotFound) != nullptr);
    CHECK(vfs_error_string(VfsError::CorruptArchive) != nullptr);
}

// ---------------------------------------------------------------------------
// LZ4 block codec
// ---------------------------------------------------------------------------

bool lz4_decode_to_string(const Bytes& block, std::string& out) {
    std::vector<std::uint8_t> decoded;
    decoded.resize(256);
    std::size_t produced = 0;
    if (!lz4::decompress_block(block.data(), block.size(), decoded.data(), decoded.size(),
                               produced)) {
        return false;
    }
    out.assign(decoded.begin(), decoded.begin() + static_cast<std::ptrdiff_t>(produced));
    return true;
}

void check_lz4_roundtrip(const Bytes& input, const char* label) {
    Bytes compressed;
    CHECK_MSG(lz4::compress_block(input.data(), input.size(), compressed), label);
    CHECK_MSG(compressed.size() <= lz4::compress_bound(input.size()), label);
    Bytes decoded;
    const bool ok = lz4::decompress_block(compressed.data(), compressed.size(), decoded,
                                          input.size());
    CHECK_MSG(ok, label);
    CHECK_MSG(decoded == input, label);
}

void test_lz4_window() {
    struct MemoryInput {
        const Bytes& src;
        std::size_t offset = 0;
        bool read(std::uint8_t* dst, std::size_t n) {
            if (n > src.size() - offset) return false;
            std::memcpy(dst, src.data() + offset, n);
            offset += n;
            return true;
        }
    };
    Bytes history(lz4::kWindowSize);
    // A long overlapping match crosses the dictionary wrap, the start of
    // the requested range and the start of a subsequent range.
    Bytes input(2 * lz4::kWindowSize + 123);
    for (std::size_t i = 0; i < input.size(); ++i) input[i] = static_cast<std::uint8_t>(i % 3);
    Bytes encoded;
    CHECK(lz4::compress_block(input.data(), input.size(), encoded));
    MemoryInput source{encoded};
    lz4::WindowReader<MemoryInput> reader(source, encoded.size(), input.size(), history.data());
    std::uint8_t dst[24]{};
    for (const std::size_t pos : {lz4::kWindowSize - 7, 2 * lz4::kWindowSize - 1}) {
        CHECK(reader.read_at(pos, dst, sizeof(dst)));
        CHECK(std::memcmp(dst, input.data() + pos, sizeof(dst)) == 0);
        CHECK(!reader.read_at(pos, dst, 1));
    }
    CHECK(!reader.read_at(input.size() - 2, dst, 3));
    CHECK(!reader.read_at(input.size() - 2, nullptr, 1));
    CHECK(reader.finish());

    const auto validate = [&](const Bytes& block, std::size_t decoded) {
        MemoryInput in{block};
        lz4::WindowReader<MemoryInput> r(in, block.size(), decoded, history.data());
        return r.finish();
    };
    CHECK(validate({}, 0));
    CHECK(validate({0}, 0));
    CHECK(!validate({0x10, 'a', 0, 0}, 5));  // zero offset
    CHECK(!validate({0x10, 'a', 2, 0}, 5));  // before beginning of block
    CHECK(!validate({0xF0, 255}, 300));      // missing literal extension
    CHECK(!validate({0x1F, 'a', 1, 0, 255}, 300));
    CHECK(!validate({0x20, 'a'}, 2));
    CHECK(!validate({0x10, 'a'}, 2));
    CHECK(!validate({0x20, 'a', 'b'}, 1));
    CHECK(!validate({0x10, 'a', 1}, 1));
}

void test_lz4() {
    // Hand-crafted standard block: "abcd" literal + 4-byte match at offset 4 + "efghi".
    {
        const Bytes block = {0x40, 'a', 'b', 'c', 'd', 0x04, 0x00, 0x50, 'e', 'f', 'g', 'h', 'i'};
        std::string text;
        CHECK(lz4_decode_to_string(block, text));
        CHECK(text == "abcdabcdefghi");
    }
    // Overlapping match (offset 1, length 7) producing a run.
    {
        const Bytes block = {0x13, 'a', 0x01, 0x00, 0x50, 'b', 'c', 'd', 'e', 'f'};
        std::string text;
        CHECK(lz4_decode_to_string(block, text));
        CHECK(text == "aaaaaaaabcdef");
    }
    // Malformed blocks.
    {
        Bytes out(64, 0);
        std::size_t produced = 0;
        const Bytes bad_offset0 = {0x40, 'a', 'b', 'c', 'd', 0x00, 0x00};
        CHECK(!lz4::decompress_block(bad_offset0.data(), bad_offset0.size(), out.data(),
                                     out.size(), produced));
        const Bytes bad_offset_oob = {0x40, 'a', 'b', 'c', 'd', 0x05, 0x00};
        CHECK(!lz4::decompress_block(bad_offset_oob.data(), bad_offset_oob.size(), out.data(),
                                     out.size(), produced));
        const Bytes truncated_literals = {0x40, 'a', 'b'};
        CHECK(!lz4::decompress_block(truncated_literals.data(), truncated_literals.size(),
                                     out.data(), out.size(), produced));
        const Bytes truncated_match_ext = {0x4F, 'a', 'b', 'c', 'd', 0x04, 0x00};
        CHECK(!lz4::decompress_block(truncated_match_ext.data(), truncated_match_ext.size(),
                                     out.data(), out.size(), produced));
        const Bytes truncated_lit_ext = {0xF0, 0xFF};
        CHECK(!lz4::decompress_block(truncated_lit_ext.data(), truncated_lit_ext.size(),
                                     out.data(), out.size(), produced));
        const Bytes too_large = {0x40, 'a', 'b', 'c', 'd', 0x04, 0x00, 0x50, 'e', 'f', 'g', 'h',
                                 'i'};
        std::uint8_t small[10];
        CHECK(!lz4::decompress_block(too_large.data(), too_large.size(), small, sizeof(small),
                                     produced));
        const Bytes bad_src = {0x40, 'a', 'b', 'c', 'd', 0x06, 0x00};
        CHECK(!lz4::decompress_block(bad_src.data(), bad_src.size(), out.data(), out.size(),
                                     produced));
    }
    // Pin the crafted block output from our own encoder for a simple input.
    {
        Bytes compressed;
        CHECK(lz4::compress_block(nullptr, 0, compressed));
        CHECK(compressed.empty());
        Bytes decoded;
        CHECK(lz4::decompress_block(compressed.data(), compressed.size(), decoded, 0));
        CHECK(decoded.empty());
        CHECK(!lz4::compress_block(nullptr, 5, compressed));
    }
    // Round trips across sizes and patterns.
    check_lz4_roundtrip(Bytes(), "empty");
    check_lz4_roundtrip(Bytes{0x42}, "single byte");
    check_lz4_roundtrip(bytes_of("abc"), "3 bytes");
    check_lz4_roundtrip(bytes_of("abcdefghijkl"), "12 bytes");
    check_lz4_roundtrip(bytes_of("abcdefghijklm"), "13 bytes");
    check_lz4_roundtrip(bytes_of("abcdabcdabcdabcdabcdabcd"), "repeated small");
    check_lz4_roundtrip(bytes_of("0123456789abcdef0123456789abcdef0123456789abcdef"), "16 repeat");

    Bytes run(10000, 0x5A);
    check_lz4_roundtrip(run, "10k run");
    {
        Bytes compressed;
        CHECK(lz4::compress_block(run.data(), run.size(), compressed));
        CHECK(compressed.size() < run.size() / 4);
    }

    Bytes repeated;
    for (int i = 0; i < 300; ++i) {
        const std::string chunk = "pocketxp-vfs-synthetic-chunk-";
        repeated.insert(repeated.end(), chunk.begin(), chunk.end());
    }
    check_lz4_roundtrip(repeated, "repeated text");
    {
        Bytes compressed;
        CHECK(lz4::compress_block(repeated.data(), repeated.size(), compressed));
        CHECK(compressed.size() < repeated.size() / 2);
    }

    const Bytes random_small = pattern_bytes(64, 7);
    check_lz4_roundtrip(random_small, "random 64");
    const Bytes random_med = pattern_bytes(5000, 99);
    check_lz4_roundtrip(random_med, "random 5000");
    const Bytes random_big = pattern_bytes(70000, 12345);
    check_lz4_roundtrip(random_big, "random 70000");

    Bytes mixed = pattern_bytes(200, 11);
    const Bytes filler(500, 0x00);
    mixed.insert(mixed.end(), filler.begin(), filler.end());
    const Bytes tail = pattern_bytes(300, 12);
    mixed.insert(mixed.end(), tail.begin(), tail.end());
    check_lz4_roundtrip(mixed, "mixed");

    // Large literal length (>= 15 and extension >= 255) roundtrip.
    const Bytes big_literals = pattern_bytes(4000, 555);
    check_lz4_roundtrip(big_literals, "large literals");
}

// ---------------------------------------------------------------------------
// LooseDirVfs
// ---------------------------------------------------------------------------

void test_loose_dir() {
    TempDir tmp("loose");
    const fs::path root = tmp.path / "game";
    const std::string overworld = "PNG-OVERWORLD-BYTES";
    const std::string title_png = "TITLE-PNG";
    const std::string title_jpg = "TITLE-JPG-LONGER";
    const std::string theme = "OGG-THEME";
    const std::string click = "WAV-CLICK";
    const std::string mixed = "MIXED-DATA";

    write_bytes(root / "Graphics" / "Tilesets" / "Overworld.png", bytes_of(overworld));
    write_bytes(root / "Graphics" / "Pictures" / "Title.png", bytes_of(title_png));
    write_bytes(root / "Graphics" / "Pictures" / "Title.jpg", bytes_of(title_jpg));
    write_bytes(root / "Audio" / "BGM" / "Theme.ogg", bytes_of(theme));
    write_bytes(root / "Audio" / "SE" / "Click.wav", bytes_of(click));
    write_bytes(root / "Data" / "Mixed.txt", bytes_of(mixed));
    write_bytes(root / "Empty.dat", Bytes());
    write_bytes(root / "Misc" / "Icon.BMP", bytes_of("BMP"));

    LooseDirVfs vfs;
    CHECK(!vfs.is_mounted());
    CHECK(vfs.exists("anything") == false);
    CHECK(vfs.mount("") == VfsError::InvalidPath);
    CHECK(vfs.mount((tmp.path / "does_not_exist").string()) == VfsError::IoError);
    CHECK(!vfs.is_mounted());

    CHECK(vfs.mount(root.string()) == VfsError::Ok);
    CHECK(vfs.is_mounted());
    CHECK(vfs.entry_count() == 8);

    // exists: case-insensitive, backslash-tolerant, traversal rejected.
    CHECK(vfs.exists("graphics/tilesets/overworld.png"));
    CHECK(vfs.exists("Graphics\\Tilesets\\Overworld.PNG"));
    CHECK(vfs.exists("./Audio/BGM/Theme.ogg"));
    CHECK(vfs.exists("Misc/Icon.BMP"));
    CHECK(vfs.exists("misc/icon.bmp"));
    CHECK(!vfs.exists("graphics/tilesets/overworld"));
    CHECK(!vfs.exists("missing/file.png"));
    CHECK(!vfs.exists("../game/Data/Mixed.txt"));
    CHECK(!vfs.exists(""));

    // stat.
    VfsEntry entry;
    CHECK(vfs.stat("Graphics/Tilesets/Overworld.png", entry) == VfsError::Ok);
    CHECK(entry.path == "graphics/tilesets/overworld.png");
    CHECK(entry.size == overworld.size());
    CHECK(entry.asset_type == VfsAssetType::Raw);
    CHECK(entry.compression == VfsCompression::None);
    CHECK(entry.data_offset == 0);
    CHECK(entry.stored_size == overworld.size());
    CHECK(vfs.stat("Data/Mixed.txt", entry) == VfsError::Ok);
    CHECK(entry.size == mixed.size());
    CHECK(vfs.stat("Empty.dat", entry) == VfsError::Ok);
    CHECK(entry.size == 0);
    CHECK(vfs.stat("Nope.bin", entry) == VfsError::NotFound);
    CHECK(vfs.stat("../escape", entry) == VfsError::InvalidPath);

    // read_file.
    Bytes data;
    CHECK(vfs.read_file("graphics/tilesets/overworld.png", data) == VfsError::Ok);
    CHECK(data == bytes_of(overworld));
    CHECK(vfs.read_file("AUDIO/BGM/THEME.OGG", data) == VfsError::Ok);
    CHECK(data == bytes_of(theme));
    CHECK(vfs.read_file("Data/Mixed.txt", data) == VfsError::Ok);
    CHECK(data == bytes_of(mixed));
    CHECK(vfs.read_file("Misc/Icon.BMP", data) == VfsError::Ok);
    CHECK(data == bytes_of("BMP"));
    CHECK(vfs.read_file("Empty.dat", data) == VfsError::Ok);
    CHECK(data.empty());
    CHECK(vfs.read_file("missing/file.png", data) == VfsError::NotFound);
    CHECK(data.empty());
    CHECK(vfs.read_file("../game/Data/Mixed.txt", data) == VfsError::InvalidPath);
    CHECK(data.empty());

    // find_with_extensions: exact, extension priority and case-insensitivity.
    const std::vector<std::string> image_exts = {".png", ".jpg", ".gif", ".bmp"};
    const std::vector<std::string> audio_exts = {"ogg", ".wav", ".mp3", ".mid"};
    CHECK(vfs.find_with_extensions("Graphics/Tilesets/Overworld", image_exts) ==
          "graphics/tilesets/overworld.png");
    CHECK(vfs.find_with_extensions("Graphics/Pictures/Title", image_exts) ==
          "graphics/pictures/title.png");
    CHECK(vfs.find_with_extensions("Graphics/Pictures/Title", {".jpg", ".png"}) ==
          "graphics/pictures/title.jpg");
    CHECK(vfs.find_with_extensions("Graphics/Pictures/Title.png", {".jpg"}) ==
          "graphics/pictures/title.png");
    CHECK(vfs.find_with_extensions("Audio/BGM/Theme", audio_exts) == "audio/bgm/theme.ogg");
    CHECK(vfs.find_with_extensions("Audio/SE/Click", audio_exts) == "audio/se/click.wav");
    CHECK(vfs.find_with_extensions("Misc/Icon", {".bmp"}) == "misc/icon.bmp");
    CHECK(vfs.find_with_extensions("Graphics/Tilesets/Ghost", image_exts).empty());
    CHECK(vfs.find_with_extensions("../Graphics/Tilesets/Overworld", image_exts).empty());

    // list_prefix: deterministic sorted order and path-boundary matching.
    const std::vector<VfsEntry> all = vfs.list_prefix("");
    const std::vector<std::string> expected_all = {
        "audio/bgm/theme.ogg", "audio/se/click.wav",       "data/mixed.txt",
        "empty.dat",           "graphics/pictures/title.jpg", "graphics/pictures/title.png",
        "graphics/tilesets/overworld.png", "misc/icon.bmp",
    };
    CHECK(all.size() == expected_all.size());
    for (std::size_t i = 0; i < all.size() && i < expected_all.size(); ++i) {
        CHECK(all[i].path == expected_all[i]);
    }
    const std::vector<VfsEntry> audio = vfs.list_prefix("AUDIO");
    CHECK(audio.size() == 2);
    if (audio.size() == 2) {
        CHECK(audio[0].path == "audio/bgm/theme.ogg");
        CHECK(audio[1].path == "audio/se/click.wav");
    }
    const std::vector<VfsEntry> audio_se = vfs.list_prefix("audio/se/");
    CHECK(audio_se.size() == 1);
    const std::vector<VfsEntry> boundary = vfs.list_prefix("audi");
    CHECK(boundary.empty());
    const std::vector<VfsEntry> tilesets = vfs.list_prefix("Graphics/Tilesets/");
    CHECK(tilesets.size() == 1);
    if (!tilesets.empty()) {
        CHECK(tilesets[0].path == "graphics/tilesets/overworld.png");
        CHECK(tilesets[0].size == overworld.size());
    }
    CHECK(vfs.list_prefix("../x").empty());
}

// ---------------------------------------------------------------------------
// RgssadVfs
// ---------------------------------------------------------------------------

void test_rgssad() {
    TempDir tmp("rgssad");

    const Bytes overworld = pattern_bytes(256, 1);
    const Bytes theme = pattern_bytes(37, 2);
    const Bytes one = bytes_of("X");
    const Bytes three = bytes_of("abc");
    const Bytes five = bytes_of("12345");
    const Bytes scripts = pattern_bytes(1024, 3);

    const std::vector<RgssadSpec> entries = {
        {"Graphics\\Tilesets\\Overworld.png", overworld},
        {"Audio/BGM/Theme.ogg", theme},
        {"Data/Empty.bin", Bytes()},
        {"Data/One.txt", one},
        {"data/Three.bin", three},
        {"DATA/Five.dat", five},
        {"Scripts.rxdata", scripts},
    };

    const fs::path v1_path = tmp.path / "game_v1.rgssad";
    write_bytes(v1_path, build_rgssad(1, entries));

    RgssadVfs v1;
    CHECK(!v1.is_open());
    CHECK(v1.open((tmp.path / "missing.rgssad").string()) == VfsError::IoError);
    CHECK(v1.open(v1_path.string()) == VfsError::Ok);
    CHECK(v1.is_open());
    CHECK(v1.version() == 1);
    CHECK(v1.entry_count() == entries.size());

    const std::vector<std::string> expect_paths = {
        "audio/bgm/theme.ogg",   "data/empty.bin", "data/five.dat",
        "data/one.txt",          "data/three.bin", "graphics/tilesets/overworld.png",
        "scripts.rxdata",
    };
    for (const std::string& p : expect_paths) {
        CHECK_MSG(v1.exists(p), p.c_str());
    }
    CHECK(v1.exists("GRAPHICS\\TILESETS\\OVERWORLD.PNG"));
    CHECK(!v1.exists("data/missing.bin"));
    CHECK(!v1.exists("../game_v1.rgssad"));
    CHECK(!v1.exists(""));

    auto verify_entry = [&](RgssadVfs& vfs, const std::string& path, const Bytes& expected) {
        VfsEntry st;
        CHECK(vfs.stat(path, st) == VfsError::Ok);
        CHECK(st.path == path);
        CHECK(st.size == expected.size());
        CHECK(st.stored_size == expected.size());
        CHECK(st.asset_type == VfsAssetType::Raw);
        CHECK(st.compression == VfsCompression::None);
        CHECK(st.data_offset >= 8);
        Bytes got;
        CHECK(vfs.read_file(path, got) == VfsError::Ok);
        CHECK(got == expected);
    };
    verify_entry(v1, "graphics/tilesets/overworld.png", overworld);
    verify_entry(v1, "audio/bgm/theme.ogg", theme);
    verify_entry(v1, "data/empty.bin", Bytes());
    verify_entry(v1, "data/one.txt", one);
    verify_entry(v1, "data/three.bin", three);
    verify_entry(v1, "data/five.dat", five);
    verify_entry(v1, "scripts.rxdata", scripts);

    VfsEntry st;
    CHECK(v1.stat("nope.bin", st) == VfsError::NotFound);
    CHECK(v1.stat("../bad", st) == VfsError::InvalidPath);
    Bytes out;
    CHECK(v1.read_file("nope.bin", out) == VfsError::NotFound);
    CHECK(out.empty());
    CHECK(v1.read_file("../bad", out) == VfsError::InvalidPath);

    const std::vector<VfsEntry> all = v1.list_prefix("");
    CHECK(all.size() == expect_paths.size());
    for (std::size_t i = 0; i < all.size() && i < expect_paths.size(); ++i) {
        CHECK(all[i].path == expect_paths[i]);
    }
    const std::vector<VfsEntry> data_entries = v1.list_prefix("DATA/");
    CHECK(data_entries.size() == 4);
    if (data_entries.size() == 4) {
        CHECK(data_entries[0].path == "data/empty.bin");
        CHECK(data_entries[1].path == "data/five.dat");
        CHECK(data_entries[2].path == "data/one.txt");
        CHECK(data_entries[3].path == "data/three.bin");
    }
    const std::vector<VfsEntry> boundary = v1.list_prefix("dat");
    CHECK(boundary.empty());
    CHECK(v1.find_with_extensions("Audio/BGM/Theme", {".ogg", ".wav"}) == "audio/bgm/theme.ogg");
    CHECK(v1.find_with_extensions("Data/Five", {".dat"}) == "data/five.dat");
    CHECK(v1.find_with_extensions("Data/Nothing", {".dat"}).empty());

    // Real RGSS3A (version 3) archive.
    {
        const fs::path v3_path = tmp.path / "game_v3.rgss3a";
        const Bytes v3_a = pattern_bytes(300, 7);
        const Bytes v3_b = pattern_bytes(5, 8);
        const Bytes v3_c = bytes_of("tail-data");
        const std::vector<Rgssad3Spec> v3_entries = {
            {"Graphics\\System\\Window.png", v3_a, 0x12345678u},
            {"Data/Empty.bin", Bytes(), 0xCAFEBABEu},
            {"Data/Map001.rvdata2", v3_b, 0u},
            {"Scripts.rvdata2", v3_c, 0xFFFFFFFFu},
        };
        write_bytes(v3_path, build_rgss3a(0xA5C3E1F7u, v3_entries));
        RgssadVfs v3;
        CHECK(v3.open(v3_path.string()) == VfsError::Ok);
        CHECK(v3.is_open());
        CHECK(v3.version() == 3);
        CHECK(v3.entry_count() == 4);
        verify_entry(v3, "graphics/system/window.png", v3_a);
        verify_entry(v3, "data/empty.bin", Bytes());
        verify_entry(v3, "data/map001.rvdata2", v3_b);
        verify_entry(v3, "scripts.rvdata2", v3_c);
        CHECK(v3.exists("GRAPHICS\\SYSTEM\\WINDOW.PNG"));
        CHECK(v3.list_prefix("data/").size() == 2);

        // v3 missing-file & traversal error handling matches v1 semantics.
        VfsEntry v3_st;
        Bytes v3_out;
        CHECK(v3.stat("data/missing.bin", v3_st) == VfsError::NotFound);
        CHECK(v3.stat("../escape", v3_st) == VfsError::InvalidPath);
        CHECK(v3.read_file("data/missing.bin", v3_out) == VfsError::NotFound);
        CHECK(v3_out.empty());
        CHECK(v3.read_file("../escape", v3_out) == VfsError::InvalidPath);
        CHECK(v3.find_with_extensions("Data/Nothing", {".bin", ".dat"}).empty());
        CHECK(v3.find_with_extensions("Graphics/System/Window", {".png"}) ==
              "graphics/system/window.png");
        CHECK(v3.find_with_extensions("DATA\\MAP001", {".rvdata2"}) == "data/map001.rvdata2");

        // Header-only v3 archive: just the terminator.
        const fs::path v3_empty_path = tmp.path / "empty.rgss3a";
        write_bytes(v3_empty_path, build_rgss3a(1u, {}));
        RgssadVfs v3_empty;
        CHECK(v3_empty.open(v3_empty_path.string()) == VfsError::Ok);
        CHECK(v3_empty.version() == 3);
        CHECK(v3_empty.entry_count() == 0);

        const auto expect_v3_error = [&](const Bytes& bytes, VfsError expected, const char* label) {
            const fs::path p = tmp.path / "corrupt3.rgss3a";
            write_bytes(p, bytes);
            RgssadVfs bad;
            const VfsError err = bad.open(p.string());
            CHECK_MSG(err == expected, label);
            CHECK_MSG(!bad.is_open(), label);
        };
        const Bytes v3_valid = build_rgss3a(0xA5C3E1F7u, v3_entries);
        Bytes v3_trunc_payload = v3_valid;
        v3_trunc_payload.pop_back();
        expect_v3_error(v3_trunc_payload, VfsError::CorruptArchive, "v3 truncated payload");
        Bytes v3_no_terminator(v3_valid.begin(), v3_valid.begin() + 12);
        expect_v3_error(v3_no_terminator, VfsError::CorruptArchive, "v3 missing terminator");
        expect_v3_error(Bytes(v3_valid.begin(), v3_valid.begin() + 10), VfsError::CorruptArchive,
                        "v3 short header");
        expect_v3_error(build_rgss3a(5u, {{"../evil.txt", one, 1u}}), VfsError::CorruptArchive,
                        "v3 path traversal");
    }

    // Version 2 (and any version other than 1 or 3) is unsupported.
    for (std::uint8_t bad_ver : {std::uint8_t(0), std::uint8_t(2), std::uint8_t(4),
                                 std::uint8_t(255)}) {
        const fs::path vx_path = tmp.path / "game_vx.rgssad";
        write_bytes(vx_path, build_rgssad(bad_ver, {{"Data/Version.txt", pattern_bytes(19, 42)}}));
        RgssadVfs vx;
        CHECK(vx.open(vx_path.string()) == VfsError::Unsupported);
        CHECK(!vx.is_open());
    }

    // Empty archive (header only).
    const fs::path empty_path = tmp.path / "empty.rgssad";
    write_bytes(empty_path, build_rgssad(1, {}));
    RgssadVfs empty;
    CHECK(empty.open(empty_path.string()) == VfsError::Ok);
    CHECK(empty.entry_count() == 0);
    CHECK(!empty.exists("a"));
    CHECK(empty.read_file("a", out) == VfsError::NotFound);
    CHECK(empty.list_prefix("").empty());

    // Corrupt archives.
    const auto expect_open_error = [&](const Bytes& bytes, VfsError expected, const char* label) {
        const fs::path p = tmp.path / "corrupt.rgssad";
        write_bytes(p, bytes);
        RgssadVfs bad;
        const VfsError err = bad.open(p.string());
        CHECK_MSG(err == expected, label);
        CHECK_MSG(!bad.is_open(), label);
        CHECK_MSG(!bad.exists("data/one.txt"), label);
    };

    const Bytes valid = build_rgssad(1, {{"Data/One.txt", one}});
    {
        Bytes bad_magic = valid;
        bad_magic[0] = 'X';
        expect_open_error(bad_magic, VfsError::CorruptArchive, "bad magic");

        Bytes bad_magic_null = valid;
        bad_magic_null[6] = 'Z';
        expect_open_error(bad_magic_null, VfsError::CorruptArchive, "bad magic terminator");

        Bytes bad_version = valid;
        bad_version[7] = 2;
        expect_open_error(bad_version, VfsError::Unsupported, "bad version");

        expect_open_error(Bytes{1, 2, 3, 4}, VfsError::CorruptArchive, "short header");
        expect_open_error(Bytes(), VfsError::CorruptArchive, "empty file");

        Bytes truncated = valid;
        truncated.pop_back();
        expect_open_error(truncated, VfsError::CorruptArchive, "truncated payload");

        Bytes trailing = valid;
        trailing.push_back(0xAA);
        trailing.push_back(0xBB);
        expect_open_error(trailing, VfsError::CorruptArchive, "trailing garbage");

        Bytes trailing_three = valid;
        trailing_three.push_back(0);
        trailing_three.push_back(0);
        trailing_three.push_back(0);
        expect_open_error(trailing_three, VfsError::CorruptArchive, "short trailing bytes");

        const Bytes traversal = build_rgssad(1, {{"../evil.txt", one}});
        expect_open_error(traversal, VfsError::CorruptArchive, "path traversal name");

        const Bytes traversal2 = build_rgssad(1, {{"data/../../evil.txt", one}});
        expect_open_error(traversal2, VfsError::CorruptArchive, "nested path traversal");

        // A name truncated mid-way must be rejected without over-reading.
        Bytes cut = valid;
        cut.resize(8 + 4 + 3);
        expect_open_error(cut, VfsError::CorruptArchive, "truncated name");
    }
}

// ---------------------------------------------------------------------------
// PxpArchiveVfs
// ---------------------------------------------------------------------------

void test_pxp() {
    TempDir tmp("pxp");

    const Bytes raw_payload = pattern_bytes(100, 21);
    const Bytes lz4_payload = [] {
        Bytes b;
        const std::string unit = "pocketxp-vfs-lz4-entry-pattern-";
        for (int i = 0; i < 64; ++i) {
            b.insert(b.end(), unit.begin(), unit.end());
        }
        return b;
    }();
    const Bytes click_payload = bytes_of("click-wave");
    const Bytes script_payload = bytes_of("# synthetic patch payload");

    const std::vector<TexPageSpec> tex_pages = [] {
        TexPageSpec p1;
        p1.page_w_pot = 1024;
        p1.page_h_pot = 256;
        p1.logical_w = 1024;
        p1.logical_h = 256;
        p1.texels = pattern_bytes(300, 31);
        TexPageSpec p2;
        p2.page_w_pot = 128;
        p2.page_h_pot = 256;
        p2.logical_w = 76;
        p2.logical_h = 256;
        p2.texels = pattern_bytes(160, 32);
        return std::vector<TexPageSpec>{p1, p2};
    }();
    const Bytes tex_payload = build_tex_pica(1100, 256, 2, tex_pages);

    AudSpec aud_spec;
    aud_spec.sample_rate = 32768;
    aud_spec.channels = 2;
    aud_spec.flags = 0x01;
    aud_spec.total_samples = 44100;
    aud_spec.loop_start = 1000;
    aud_spec.loop_length = 30000;
    aud_spec.coefficients = {
        {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, -14, 15},
        {-100, 200, -300, 400, -500, 600, -700, 800, 0, 1, -1, 2, -2, 3, -3, 32767},
    };
    aud_spec.initial_predictor = {-1234, 567};
    aud_spec.initial_scale = {0x0040, 0x01F0};
    aud_spec.frames = pattern_bytes(128, 77);
    const Bytes aud_payload = build_aud_adpcm(aud_spec);

    std::vector<PxpSpec> specs = {
        {"Data/Raw.bin", raw_payload, VfsAssetType::Raw, VfsCompression::None, 0},
        {"Data/Compressed.bin", lz4_payload, VfsAssetType::Raw, VfsCompression::Lz4, 0},
        {"Graphics/Tilesets/Overworld", tex_payload, VfsAssetType::TexPica, VfsCompression::Lz4,
         0x0003},
        {"Audio/BGM/Theme", aud_payload, VfsAssetType::AudAdpcm, VfsCompression::None, 0x0005},
        {"Audio/SE/Click.wav", click_payload, VfsAssetType::Raw, VfsCompression::None, 0},
        {"Data/Empty.bin", Bytes(), VfsAssetType::Raw, VfsCompression::None, 0},
        {"Data/EmptyLz4.bin", Bytes(), VfsAssetType::Raw, VfsCompression::Lz4, 0},
        {"Patches/Scripts", script_payload, VfsAssetType::ScriptPatch, VfsCompression::None, 1},
        {"collision/beta", bytes_of("beta"), VfsAssetType::Raw, VfsCompression::None, 0},
    };
    const Bytes archive_bytes = build_pxp(specs);
    const fs::path pxp_path = tmp.path / "test.pxp";
    write_bytes(pxp_path, archive_bytes);

    PxpArchiveVfs vfs;
    CHECK(!vfs.is_open());
    CHECK(vfs.open((tmp.path / "missing.pxp").string()) == VfsError::IoError);
    CHECK(vfs.open("") == VfsError::InvalidPath);
    CHECK(vfs.open(pxp_path.string()) == VfsError::Ok);
    CHECK(vfs.is_open());
    CHECK(vfs.version_major() == 1);
    CHECK(vfs.version_minor() == 0);
    CHECK(vfs.archive_flags() == 0);
    CHECK(vfs.entry_count() == specs.size());

    // exists & case-insensitivity.
    CHECK(vfs.exists("data/raw.bin"));
    CHECK(vfs.exists("DATA\\RAW.BIN"));
    CHECK(vfs.exists("./Graphics/Tilesets/Overworld"));
    CHECK(vfs.exists("graphics/tilesets/overworld"));
    CHECK(vfs.exists("Audio/BGM/Theme"));
    CHECK(vfs.exists("data/empty.bin"));
    CHECK(vfs.exists("data/emptylz4.bin"));
    CHECK(vfs.exists("patches/scripts"));
    CHECK(vfs.exists("collision/beta"));
    CHECK(!vfs.exists("data/missing.bin"));
    CHECK(!vfs.exists("../test.pxp"));
    CHECK(!vfs.exists(""));

    // stat.
    VfsEntry st;
    CHECK(vfs.stat("Data/Raw.bin", st) == VfsError::Ok);
    CHECK(st.path == "data/raw.bin");
    CHECK(st.size == raw_payload.size());
    CHECK(st.stored_size == raw_payload.size());
    CHECK(st.asset_type == VfsAssetType::Raw);
    CHECK(st.compression == VfsCompression::None);
    CHECK(st.flags == 0);
    CHECK(st.data_offset % 64 == 0);

    CHECK(vfs.stat("Data/Compressed.bin", st) == VfsError::Ok);
    CHECK(st.size == lz4_payload.size());
    CHECK(st.stored_size < lz4_payload.size());
    CHECK(st.compression == VfsCompression::Lz4);
    CHECK(st.data_offset % 64 == 0);

    CHECK(vfs.stat("Graphics/Tilesets/Overworld", st) == VfsError::Ok);
    CHECK(st.asset_type == VfsAssetType::TexPica);
    CHECK(st.compression == VfsCompression::Lz4);
    CHECK(st.flags == 0x0003);
    CHECK(st.size == tex_payload.size());

    CHECK(vfs.stat("Audio/BGM/Theme", st) == VfsError::Ok);
    CHECK(st.asset_type == VfsAssetType::AudAdpcm);
    CHECK(st.compression == VfsCompression::None);
    CHECK(st.flags == 0x0005);
    CHECK(st.size == aud_payload.size());

    CHECK(vfs.stat("Patches/Scripts", st) == VfsError::Ok);
    CHECK(st.asset_type == VfsAssetType::ScriptPatch);
    CHECK(st.flags == 1);

    CHECK(vfs.stat("Data/Empty.bin", st) == VfsError::Ok);
    CHECK(st.size == 0);
    CHECK(st.stored_size == 0);
    CHECK(vfs.stat("Data/EmptyLz4.bin", st) == VfsError::Ok);
    CHECK(st.size == 0);
    CHECK(st.stored_size == 0);
    CHECK(st.compression == VfsCompression::Lz4);

    CHECK(vfs.stat("missing.bin", st) == VfsError::NotFound);
    CHECK(vfs.stat("../bad", st) == VfsError::InvalidPath);

    // read_file.
    Bytes data;
    CHECK(vfs.read_file("DATA/RAW.BIN", data) == VfsError::Ok);
    CHECK(data == raw_payload);
    CHECK(vfs.read_file("Data/Compressed.bin", data) == VfsError::Ok);
    CHECK(data == lz4_payload);
    CHECK(vfs.read_file("Graphics/Tilesets/Overworld", data) == VfsError::Ok);
    CHECK(data == tex_payload);
    CHECK(vfs.read_file("Audio/BGM/Theme", data) == VfsError::Ok);
    CHECK(data == aud_payload);
    CHECK(vfs.read_file("Audio/SE/Click.wav", data) == VfsError::Ok);
    CHECK(data == click_payload);
    CHECK(vfs.read_file("Data/Empty.bin", data) == VfsError::Ok);
    CHECK(data.empty());
    CHECK(vfs.read_file("Data/EmptyLz4.bin", data) == VfsError::Ok);
    CHECK(data.empty());
    CHECK(vfs.read_file("Patches/Scripts", data) == VfsError::Ok);
    CHECK(data == script_payload);
    CHECK(vfs.read_file("collision/beta", data) == VfsError::Ok);
    CHECK(data == bytes_of("beta"));
    CHECK(vfs.read_file("nope", data) == VfsError::NotFound);
    CHECK(vfs.read_file("../nope", data) == VfsError::InvalidPath);

    // find_with_extensions.
    const std::vector<std::string> bin_exts = {".bin", ".txt"};
    CHECK(vfs.find_with_extensions("Data/Raw", bin_exts) == "data/raw.bin");
    CHECK(vfs.find_with_extensions("Graphics/Tilesets/Overworld", {".png", ".jpg"}) ==
          "graphics/tilesets/overworld");
    CHECK(vfs.find_with_extensions("Audio/BGM/Theme", {".ogg"}) == "audio/bgm/theme");
    CHECK(vfs.find_with_extensions("Audio/SE/Click", {".ogg", ".wav"}) == "audio/se/click.wav");
    CHECK(vfs.find_with_extensions("Data/Nope", bin_exts).empty());
    // Extensionless TEX_PICA/AUD_ADPCM resolution with case/backslash tolerance.
    CHECK(vfs.find_with_extensions("GRAPHICS\\TILESETS\\OVERWORLD", {".png", ".jpg"}) ==
          "graphics/tilesets/overworld");
    CHECK(vfs.find_with_extensions("Audio\\BGM\\THEME", {".ogg", ".wav"}) == "audio/bgm/theme");
    CHECK(vfs.find_with_extensions("DATA\\RAW.BIN", bin_exts) == "data/raw.bin");
    CHECK(vfs.find_with_extensions("../Graphics/Tilesets/Overworld", {".png"}).empty());

    // list_prefix.
    const std::vector<VfsEntry> all = vfs.list_prefix("");
    CHECK(all.size() == specs.size());
    for (std::size_t i = 1; i < all.size(); ++i) {
        CHECK(all[i - 1].path < all[i].path);
    }
    const std::vector<VfsEntry> data_entries = vfs.list_prefix("DATA");
    CHECK(data_entries.size() == 4);
    if (data_entries.size() == 4) {
        CHECK(data_entries[0].path == "data/compressed.bin");
        CHECK(data_entries[1].path == "data/empty.bin");
        CHECK(data_entries[2].path == "data/emptylz4.bin");
        CHECK(data_entries[3].path == "data/raw.bin");
    }
    const std::vector<VfsEntry> audio_entries = vfs.list_prefix("audio/");
    CHECK(audio_entries.size() == 2);
    if (audio_entries.size() == 2) {
        CHECK(audio_entries[0].path == "audio/bgm/theme");
        CHECK(audio_entries[1].path == "audio/se/click.wav");
    }
    CHECK(vfs.list_prefix("graph").empty());
    CHECK(vfs.list_prefix("../x").empty());

    // TEX_PICA metadata.
    TexPicaMeta tex;
    CHECK(vfs.read_tex_pica_meta("Graphics\\Tilesets\\Overworld", tex) == VfsError::Ok);
    CHECK(tex.orig_width == 1100);
    CHECK(tex.orig_height == 256);
    CHECK(tex.page_count == 2);
    CHECK(tex.page_cols == 2);
    CHECK(tex.page_rows == 1);
    CHECK(tex.page_stride_x == 1024);
    CHECK(tex.page_stride_y == 1024);
    CHECK(tex.pixel_format == PicaPixelFormat::Rgba5551);
    CHECK(tex.flags == 0x01);
    CHECK(tex.pages.size() == 2);
    if (tex.pages.size() == 2) {
        CHECK(tex.pages[0].page_w_pot == 1024);
        CHECK(tex.pages[0].page_h_pot == 256);
        CHECK(tex.pages[0].logical_w == 1024);
        CHECK(tex.pages[0].logical_h == 256);
        CHECK(tex.pages[0].byte_size == tex_pages[0].texels.size());
        CHECK(tex.pages[0].payload_offset == 16 + 12);
        CHECK(tex.pages[1].page_w_pot == 128);
        CHECK(tex.pages[1].page_h_pot == 256);
        CHECK(tex.pages[1].logical_w == 76);
        CHECK(tex.pages[1].logical_h == 256);
        CHECK(tex.pages[1].byte_size == tex_pages[1].texels.size());
        CHECK(tex.pages[1].payload_offset == 16 + 12 + tex_pages[0].texels.size() + 12);
    }
    {
        // Verify metadata offsets point at the real texel bytes in the payload.
        Bytes payload;
        CHECK(vfs.read_file("Graphics/Tilesets/Overworld", payload) == VfsError::Ok);
        if (tex.pages.size() == 2 && payload.size() == tex_payload.size()) {
            const Bytes page0(payload.begin() +
                                  static_cast<std::ptrdiff_t>(tex.pages[0].payload_offset),
                              payload.begin() +
                                  static_cast<std::ptrdiff_t>(tex.pages[0].payload_offset +
                                                              tex.pages[0].byte_size));
            const Bytes page1(payload.begin() +
                                  static_cast<std::ptrdiff_t>(tex.pages[1].payload_offset),
                              payload.begin() +
                                  static_cast<std::ptrdiff_t>(tex.pages[1].payload_offset +
                                                              tex.pages[1].byte_size));
            CHECK(page0 == tex_pages[0].texels);
            CHECK(page1 == tex_pages[1].texels);
        }
    }
    CHECK(vfs.read_tex_pica_meta("Data/Raw.bin", tex) == VfsError::Unsupported);
    CHECK(vfs.read_tex_pica_meta("missing", tex) == VfsError::NotFound);
    CHECK(vfs.read_tex_pica_meta("../bad", tex) == VfsError::InvalidPath);

    // AUD_ADPCM metadata.
    AudAdpcmMeta aud;
    CHECK(vfs.read_aud_adpcm_meta("Audio/BGM/Theme", aud) == VfsError::Ok);
    CHECK(aud.sample_rate == 32768);
    CHECK(aud.channels == 2);
    CHECK(aud.flags == 0x01);
    CHECK(aud.total_samples == 44100);
    CHECK(aud.loop_start == 1000);
    CHECK(aud.loop_length == 30000);
    CHECK(aud.channel_states.size() == 2);
    if (aud.channel_states.size() == 2) {
        for (std::uint8_t ch = 0; ch < 2; ++ch) {
            const AdpcmChannelState& cs = aud.channel_states[ch];
            for (int i = 0; i < 16; ++i) {
                CHECK(cs.coefficients[i] == aud_spec.coefficients[ch][i]);
            }
            CHECK(cs.initial_predictor == aud_spec.initial_predictor[ch]);
            CHECK(cs.initial_scale == aud_spec.initial_scale[ch]);
        }
    }
    CHECK(aud.data_offset == 18 + 2 * 36);
    CHECK(aud.data_size == aud_spec.frames.size());
    {
        Bytes payload;
        CHECK(vfs.read_file("Audio/BGM/Theme", payload) == VfsError::Ok);
        if (payload.size() == aud_payload.size()) {
            const Bytes frames(payload.begin() + static_cast<std::ptrdiff_t>(aud.data_offset),
                               payload.end());
            CHECK(frames == aud_spec.frames);
        }
    }
    CHECK(vfs.read_aud_adpcm_meta("Data/Raw.bin", aud) == VfsError::Unsupported);
    CHECK(vfs.read_aud_adpcm_meta("missing", aud) == VfsError::NotFound);
    CHECK(vfs.read_aud_adpcm_meta("../bad", aud) == VfsError::InvalidPath);

    // Malformed archive validation.
    const auto expect_open_error = [&](const Bytes& bytes, VfsError expected, const char* label) {
        const fs::path p = tmp.path / "corrupt.pxp";
        write_bytes(p, bytes);
        PxpArchiveVfs bad;
        const VfsError err = bad.open(p.string());
        CHECK_MSG(err == expected, label);
        CHECK_MSG(!bad.is_open(), label);
        CHECK_MSG(!bad.exists("data/raw.bin"), label);
    };

    const Bytes simple_pxp = build_pxp({
        {"data/simple.bin", bytes_of("simple-payload"), VfsAssetType::Raw, VfsCompression::None,
         0},
    });
    {
        expect_open_error(Bytes{1, 2, 3}, VfsError::CorruptArchive, "short header");
        expect_open_error(Bytes(), VfsError::CorruptArchive, "empty archive");

        Bytes bad_magic = simple_pxp;
        bad_magic[0] = 'X';
        expect_open_error(bad_magic, VfsError::CorruptArchive, "bad magic");

        Bytes bad_major = simple_pxp;
        set_u16(bad_major, 4, 2);
        expect_open_error(bad_major, VfsError::Unsupported, "bad version major");

        Bytes truncated = simple_pxp;
        truncated.pop_back();
        expect_open_error(truncated, VfsError::CorruptArchive, "truncated payload");

        Bytes bad_index_offset = simple_pxp;
        set_u64(bad_index_offset, 16, 0);  // inside header, must be rejected
        expect_open_error(bad_index_offset, VfsError::CorruptArchive, "index in header");

        Bytes bad_index_far = simple_pxp;
        set_u64(bad_index_far, 16, 0xFFFFFFFFULL);
        expect_open_error(bad_index_far, VfsError::CorruptArchive, "index out of range");

        Bytes huge_count = simple_pxp;
        set_u32(huge_count, 12, 0xFFFFFFFFu);
        expect_open_error(huge_count, VfsError::CorruptArchive, "huge entry_count");

        Bytes bad_strings = simple_pxp;
        set_u64(bad_strings, 32, 0xFFFFFFFFULL);
        expect_open_error(bad_strings, VfsError::CorruptArchive, "strings out of range");

        Bytes unterminated_string = simple_pxp;
        const std::uint64_t str_off = get_u64(unterminated_string, 24);
        const std::uint64_t str_size = get_u64(unterminated_string, 32);
        unterminated_string[static_cast<std::size_t>(str_off + str_size - 1)] = 'X';
        expect_open_error(unterminated_string, VfsError::CorruptArchive,
                          "unterminated string");

        Bytes bad_asset_type = simple_pxp;
        bad_asset_type[64 + 28] = 9;
        expect_open_error(bad_asset_type, VfsError::CorruptArchive, "bad asset type");

        Bytes bad_compression = simple_pxp;
        bad_compression[64 + 29] = 7;
        expect_open_error(bad_compression, VfsError::Unsupported, "bad compression");

        Bytes bad_uncompressed = simple_pxp;
        set_u32(bad_uncompressed, 64 + 20,
                get_u32(bad_uncompressed, 64 + 20) + 1);  // None requires equality
        expect_open_error(bad_uncompressed, VfsError::CorruptArchive,
                          "none compression size mismatch");

        Bytes bad_data_offset = simple_pxp;
        set_u64(bad_data_offset, 64 + 8, 0xFFFFFFFFULL);
        expect_open_error(bad_data_offset, VfsError::CorruptArchive, "payload out of range");

        Bytes bad_stored_size = simple_pxp;
        set_u32(bad_stored_size, 64 + 16, 0xFFFFFFu);
        expect_open_error(bad_stored_size, VfsError::CorruptArchive, "stored size out of range");

        Bytes unsorted = build_pxp(
            {
                {"z/entry", bytes_of("z"), VfsAssetType::Raw, VfsCompression::None, 0, true,
                 100},
                {"a/entry", bytes_of("a"), VfsAssetType::Raw, VfsCompression::None, 0, true, 50},
            },
            false);
        expect_open_error(unsorted, VfsError::CorruptArchive, "unsorted index");

        Bytes bad_name_offset = simple_pxp;
        set_u32(bad_name_offset, 64 + 24, 0xFFFFu);
        expect_open_error(bad_name_offset, VfsError::CorruptArchive, "name offset out of range");

        Bytes bad_hash = build_pxp({
            {"data/badhash.bin", bytes_of("x"), VfsAssetType::Raw, VfsCompression::None, 0, true,
             0x123456789ABCDEF0ULL},
        });
        expect_open_error(bad_hash, VfsError::CorruptArchive, "path hash mismatch");
    }

    // Corrupt LZ4 payload is detected on read (not on open).
    {
        Bytes lz4_archive = build_pxp({
            {"data/comp.lz4", lz4_payload, VfsAssetType::Raw, VfsCompression::Lz4, 0},
        });
        const std::uint64_t data_off = get_u64(lz4_archive, 64 + 8);
        const std::uint32_t stored_size = get_u32(lz4_archive, 64 + 16);
        CHECK(stored_size >= 3);
        for (std::uint32_t i = 0; i < stored_size; ++i) {
            lz4_archive[static_cast<std::size_t>(data_off) + i] = 0x00;
        }
        const fs::path p = tmp.path / "bad_lz4.pxp";
        write_bytes(p, lz4_archive);
        PxpArchiveVfs bad;
        CHECK(bad.open(p.string()) == VfsError::Ok);
        Bytes out_bytes;
        CHECK(bad.read_file("data/comp.lz4", out_bytes) == VfsError::CorruptArchive);
        CHECK(out_bytes.empty());
        Bytes ok_other;
        CHECK(bad.read_file("data/other", ok_other) == VfsError::NotFound);
    }

    // Truncated TEX_PICA / AUD_ADPCM payloads are rejected by the metadata parsers.
    {
        const Bytes bad_tex = build_tex_pica(16, 16, 0, {TexPageSpec{16, 16, 16, 16,
                                                                     bytes_of("short")}});
        Bytes truncated_tex = bad_tex;
        truncated_tex.resize(truncated_tex.size() - 2);
        const Bytes meta_archive = build_pxp({
            {"graphics/broken", truncated_tex, VfsAssetType::TexPica, VfsCompression::None, 0},
            {"audio/broken", bytes_of("tiny"), VfsAssetType::AudAdpcm, VfsCompression::None, 0},
            {"audio/badchannels", Bytes(18, 0), VfsAssetType::AudAdpcm, VfsCompression::None, 0},
        });
        const fs::path p = tmp.path / "meta_bad.pxp";
        write_bytes(p, meta_archive);
        PxpArchiveVfs bad;
        CHECK(bad.open(p.string()) == VfsError::Ok);
        TexPicaMeta tex_meta;
        CHECK(bad.read_tex_pica_meta("graphics/broken", tex_meta) == VfsError::CorruptArchive);
        AudAdpcmMeta aud_meta;
        CHECK(bad.read_aud_adpcm_meta("audio/broken", aud_meta) == VfsError::CorruptArchive);
        CHECK(bad.read_aud_adpcm_meta("audio/badchannels", aud_meta) ==
              VfsError::CorruptArchive);

        Bytes wrong_pf = build_tex_pica(16, 16, 9, {TexPageSpec{16, 16, 16, 16, Bytes()}});
        const Bytes pf_archive = build_pxp({
            {"graphics/pf", wrong_pf, VfsAssetType::TexPica, VfsCompression::None, 0},
        });
        const fs::path pf_path = tmp.path / "bad_pf.pxp";
        write_bytes(pf_path, pf_archive);
        PxpArchiveVfs pf_vfs;
        CHECK(pf_vfs.open(pf_path.string()) == VfsError::Ok);
        CHECK(pf_vfs.read_tex_pica_meta("graphics/pf", tex_meta) == VfsError::CorruptArchive);

        Bytes no_pages = build_tex_pica(16, 16, 0, {});
        const Bytes np_archive = build_pxp({
            {"graphics/np", no_pages, VfsAssetType::TexPica, VfsCompression::None, 0},
        });
        const fs::path np_path = tmp.path / "bad_np.pxp";
        write_bytes(np_path, np_archive);
        PxpArchiveVfs np_vfs;
        CHECK(np_vfs.open(np_path.string()) == VfsError::Ok);
        CHECK(np_vfs.read_tex_pica_meta("graphics/np", tex_meta) == VfsError::CorruptArchive);

        const auto expect_tex_bad = [&](const Bytes& tex_bytes, const char* label) {
            const Bytes arch = build_pxp({
                {"graphics/bad", tex_bytes, VfsAssetType::TexPica, VfsCompression::None, 0},
            });
            const fs::path tp = tmp.path / "bad_tex.pxp";
            write_bytes(tp, arch);
            PxpArchiveVfs tvfs;
            CHECK_MSG(tvfs.open(tp.string()) == VfsError::Ok, label);
            CHECK_MSG(tvfs.read_tex_pica_meta("graphics/bad", tex_meta) == VfsError::CorruptArchive,
                      label);
        };
        expect_tex_bad(build_tex_pica(16, 16, 0, {TexPageSpec{24, 16, 16, 16, Bytes()}}),
                       "non-POT page_w_pot");
        expect_tex_bad(build_tex_pica(4, 16, 0, {TexPageSpec{4, 16, 4, 16, Bytes()}}),
                       "page dim below 8");
        expect_tex_bad(build_tex_pica(16, 16, 0, {TexPageSpec{2048, 16, 16, 16, Bytes()}}),
                       "page dim above 1024");
        expect_tex_bad(build_tex_pica(16, 16, 0, {TexPageSpec{16, 16, 12, 16, Bytes()}}),
                       "mismatched logical_w");
        expect_tex_bad(build_tex_pica(1100, 16, 0, {TexPageSpec{1024, 16, 1024, 16, Bytes()}}),
                       "wrong page_count for grid");
        expect_tex_bad(build_tex_pica(0, 16, 0, {TexPageSpec{16, 16, 0, 16, Bytes()}}),
                       "zero orig_width");

        AudSpec ch3 = aud_spec;
        ch3.channels = 3;
        ch3.coefficients.resize(3, std::vector<std::int16_t>(16, 0));
        ch3.initial_predictor.resize(3, 0);
        ch3.initial_scale.resize(3, 0);
        const Bytes ch3_payload = build_aud_adpcm(ch3);
        const Bytes ch3_archive = build_pxp({
            {"audio/ch3", ch3_payload, VfsAssetType::AudAdpcm, VfsCompression::None, 0},
        });
        const fs::path ch3_path = tmp.path / "bad_ch3.pxp";
        write_bytes(ch3_path, ch3_archive);
        PxpArchiveVfs ch3_vfs;
        CHECK(ch3_vfs.open(ch3_path.string()) == VfsError::Ok);
        CHECK(ch3_vfs.read_aud_adpcm_meta("audio/ch3", aud_meta) == VfsError::CorruptArchive);
    }

    // Large synthetic archive to exercise O(log N) binary search across many entries.
    {
        std::vector<PxpSpec> many;
        many.reserve(600);
        for (int i = 0; i < 600; ++i) {
            PxpSpec spec;
            char buf[64];
            std::snprintf(buf, sizeof(buf), "many/group%02d/entry%03d.bin", i % 20, i);
            spec.path = buf;
            std::string body = "payload-" + std::to_string(i);
            spec.payload = bytes_of(body);
            spec.asset_type = VfsAssetType::Raw;
            spec.compression = (i % 3 == 0) ? VfsCompression::Lz4 : VfsCompression::None;
            many.push_back(std::move(spec));
        }
        const Bytes many_bytes = build_pxp(many);
        const fs::path many_path = tmp.path / "many.pxp";
        write_bytes(many_path, many_bytes);
        PxpArchiveVfs many_vfs;
        CHECK(many_vfs.open(many_path.string()) == VfsError::Ok);
        CHECK(many_vfs.entry_count() == 600);
        for (int i = 0; i < 600; ++i) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "many/group%02d/entry%03d.bin", i % 20, i);
            Bytes got;
            CHECK(many_vfs.read_file(buf, got) == VfsError::Ok);
            CHECK(got == bytes_of("payload-" + std::to_string(i)));
        }
        CHECK(!many_vfs.exists("many/group00/entry999.bin"));
        CHECK(many_vfs.list_prefix("many/group03").size() == 30);
    }
}

// ---------------------------------------------------------------------------
// PxpArchiveVfs range reads (read_slice / read_file_into)
// ---------------------------------------------------------------------------

void test_texture_page_reads() {
    TempDir tmp("pxppages");
    // Literal-heavy page 0 exercises many file refills. Page 1 exercises
    // the match path and is requested before page 0, like a scrolled map.
    const std::vector<TexPageSpec> pages = {
        {1024, 128, 1024, 128, pattern_bytes(1024 * 128 * 2, 25)},
        {512, 128, 400, 128, Bytes(512 * 128 * 2, 0xD5)},
    };
    const Bytes payload = build_tex_pica(1424, 128, 2, pages);
    const auto path = tmp.path / "pages.pxp";
    write_bytes(path, build_pxp({
        {"tex/raw", payload, VfsAssetType::TexPica, VfsCompression::None, 0},
        {"tex/lz4", payload, VfsAssetType::TexPica, VfsCompression::Lz4, 0},
        {"data/raw", payload, VfsAssetType::Raw, VfsCompression::None, 0},
    }));
    PxpArchiveVfs vfs;
    CHECK(vfs.open(path.string()) == VfsError::Ok);
    for (const char* key : {"tex/raw", "tex/lz4"}) {
        TexPicaMeta meta;
        CHECK(vfs.read_tex_pica_meta(key, meta) == VfsError::Ok);
        CHECK(meta.pages.size() == 2);
        if (meta.pages.size() != 2) continue;
        for (const auto i : {1u, 0u}) {
            const auto& page = meta.pages[i];
            Bytes buf(page.byte_size + 1, 0x81);
            CHECK(vfs.read_tex_pica_page(key, page, buf.data(), page.byte_size - 1) ==
                  VfsError::Unsupported);
            CHECK(buf.front() == 0x81);
            CHECK(vfs.read_tex_pica_page(key, page, buf.data(), buf.size()) == VfsError::Ok);
            CHECK(buf.back() == 0x81);
            buf.pop_back();
            CHECK(buf == pages[i].texels);
        }
        Bytes full(payload.size());
        std::size_t actual = 0;
        CHECK(vfs.read_file_into(key, full.data(), full.size(), actual) == VfsError::Ok);
        CHECK(actual == full.size() && full == payload);
        auto invalid = meta.pages.back();
        ++invalid.payload_offset;
        CHECK(vfs.read_tex_pica_page(key, invalid, full.data(), full.size()) ==
              VfsError::CorruptArchive);
        CHECK(vfs.read_tex_pica_page("data/raw", meta.pages[0], full.data(), full.size()) ==
              VfsError::Unsupported);
    }
}

void test_pxp_range_reads() {
    TempDir tmp("pxprange");

    const Bytes raw_payload = pattern_bytes(4096, 41);
    const Bytes lz4_payload = [] {
        Bytes b;
        const std::string unit = "pocketxp-range-lz4-fixture-";
        for (int i = 0; i < 64; ++i) {
            b.insert(b.end(), unit.begin(), unit.end());
        }
        return b;
    }();
    const Bytes archive_bytes = build_pxp({
        {"Data/Range.bin", raw_payload, VfsAssetType::Raw, VfsCompression::None, 0},
        {"Data/RangeLz4.bin", lz4_payload, VfsAssetType::Raw, VfsCompression::Lz4, 0},
        {"Data/Empty.bin", Bytes(), VfsAssetType::Raw, VfsCompression::None, 0},
        {"Data/EmptyLz4.bin", Bytes(), VfsAssetType::Raw, VfsCompression::Lz4, 0},
    });
    const fs::path pxp_path = tmp.path / "range.pxp";
    write_bytes(pxp_path, archive_bytes);

    PxpArchiveVfs vfs;
    CHECK(vfs.open(pxp_path.string()) == VfsError::Ok);
    CHECK(vfs.entry_count() == 4);

    // --- read_slice: positioned zero-alloc reads on uncompressed entries ---
    std::uint8_t buf[64];
    std::size_t got = 0;

    CHECK(vfs.read_slice("data/range.bin", 0, buf, sizeof(buf), got) == VfsError::Ok);
    CHECK(got == 64);
    CHECK(std::memcmp(buf, raw_payload.data(), 64) == 0);

    CHECK(vfs.read_slice("data/range.bin", 1000, buf, 32, got) == VfsError::Ok);
    CHECK(got == 32);
    CHECK(std::memcmp(buf, raw_payload.data() + 1000, 32) == 0);

    // Clamped tail read: fewer bytes than requested.
    CHECK(vfs.read_slice("data/range.bin", 4090, buf, sizeof(buf), got) == VfsError::Ok);
    CHECK(got == 6);
    CHECK(std::memcmp(buf, raw_payload.data() + 4090, 6) == 0);

    // Boundary semantics: offset at/beyond EOF and zero-length reads.
    CHECK(vfs.read_slice("data/range.bin", 4096, buf, sizeof(buf), got) == VfsError::Ok);
    CHECK(got == 0);
    CHECK(vfs.read_slice("data/range.bin", 5000, buf, 8, got) == VfsError::Ok);
    CHECK(got == 0);
    CHECK(vfs.read_slice("data/range.bin", 0, buf, 0, got) == VfsError::Ok);
    CHECK(got == 0);

    // Case-insensitive backslash path.
    CHECK(vfs.read_slice("DATA\\RANGE.BIN", 8, buf, 4, got) == VfsError::Ok);
    CHECK(got == 4);
    CHECK(std::memcmp(buf, raw_payload.data() + 8, 4) == 0);

    // Chunked reassembly reconstructs the full payload.
    Bytes reassembled;
    reassembled.reserve(raw_payload.size());
    Bytes chunk(1024, 0);
    for (std::uint64_t off = 0; off < raw_payload.size(); off += 1024) {
        CHECK(vfs.read_slice("data/range.bin", off, chunk.data(), chunk.size(), got) ==
              VfsError::Ok);
        CHECK(got == std::min<std::size_t>(1024, raw_payload.size() - static_cast<std::size_t>(off)));
        reassembled.insert(reassembled.end(), chunk.begin(), chunk.begin() +
                             static_cast<std::ptrdiff_t>(got));
    }
    CHECK(reassembled == raw_payload);

    // Compressed entries (even zero-size ones) are unsupported for slicing.
    CHECK(vfs.read_slice("data/rangelz4.bin", 0, buf, 16, got) == VfsError::Unsupported);
    CHECK(got == 0);
    CHECK(vfs.read_slice("data/emptylz4.bin", 0, buf, 8, got) == VfsError::Unsupported);
    CHECK(got == 0);
    // Uncompressed empty entry behaves like a zero-byte file.
    CHECK(vfs.read_slice("data/empty.bin", 0, buf, 8, got) == VfsError::Ok);
    CHECK(got == 0);

    // Error propagation.
    CHECK(vfs.read_slice("missing.bin", 0, buf, 8, got) == VfsError::NotFound);
    CHECK(got == 0);
    CHECK(vfs.read_slice("../escape", 0, buf, 8, got) == VfsError::InvalidPath);
    CHECK(got == 0);

    // --- read_file_into: caller-provided buffer without intermediate vector ---
    std::size_t out_size = 0;

    Bytes dst(raw_payload.size(), 0);
    CHECK(vfs.read_file_into("data/range.bin", dst.data(), dst.size(), out_size) == VfsError::Ok);
    CHECK(out_size == raw_payload.size());
    CHECK(std::memcmp(dst.data(), raw_payload.data(), raw_payload.size()) == 0);

    // Oversized capacity: only out_size bytes written, canary tail preserved.
    Bytes big(raw_payload.size() + 16, 0xAB);
    CHECK(vfs.read_file_into("DATA\\RANGE.BIN", big.data(), big.size(), out_size) == VfsError::Ok);
    CHECK(out_size == raw_payload.size());
    CHECK(std::memcmp(big.data(), raw_payload.data(), raw_payload.size()) == 0);
    for (std::size_t i = raw_payload.size(); i < big.size(); ++i) {
        CHECK(big[i] == 0xAB);
    }

    // Too-small capacity is rejected without touching the buffer.
    Bytes small(raw_payload.size() - 1, 0xCD);
    CHECK(vfs.read_file_into("data/range.bin", small.data(), small.size(), out_size) ==
          VfsError::Unsupported);
    CHECK(out_size == 0);
    for (const std::uint8_t b : small) {
        CHECK(b == 0xCD);
    }

    // LZ4 entries decompress straight into the destination buffer.
    Bytes lz_dst(lz4_payload.size(), 0);
    CHECK(vfs.read_file_into("data/rangelz4.bin", lz_dst.data(), lz_dst.size(), out_size) ==
          VfsError::Ok);
    CHECK(out_size == lz4_payload.size());
    CHECK(lz_dst == lz4_payload);
    CHECK(vfs.read_file_into("data/rangelz4.bin", lz_dst.data(), lz_dst.size() - 1, out_size) ==
          VfsError::Unsupported);
    CHECK(out_size == 0);

    // Empty entries (both compressions) succeed with a zero-size output.
    CHECK(vfs.read_file_into("data/empty.bin", nullptr, 0, out_size) == VfsError::Ok);
    CHECK(out_size == 0);
    CHECK(vfs.read_file_into("data/emptylz4.bin", nullptr, 0, out_size) == VfsError::Ok);
    CHECK(out_size == 0);

    // Non-empty entries reject null destinations.
    CHECK(vfs.read_file_into("data/range.bin", nullptr, raw_payload.size(), out_size) ==
          VfsError::Unsupported);
    CHECK(out_size == 0);

    // Error propagation.
    CHECK(vfs.read_file_into("missing.bin", dst.data(), dst.size(), out_size) == VfsError::NotFound);
    CHECK(out_size == 0);
    CHECK(vfs.read_file_into("../escape", dst.data(), dst.size(), out_size) == VfsError::InvalidPath);
    CHECK(out_size == 0);
}

// ---------------------------------------------------------------------------
// CompositeVfs
// ---------------------------------------------------------------------------

void test_composite() {
    TempDir tmp("composite");
    const fs::path root = tmp.path / "loose";
    write_bytes(root / "data" / "loose_only.txt", bytes_of("LOOSE-ONLY"));
    write_bytes(root / "data" / "shared.txt", bytes_of("LOOSE-SHARED-LONGER"));
    write_bytes(root / "shared" / "banner.png", bytes_of("LOOSE-BANNER-PNG"));
    write_bytes(root / "only_loose" / "icon.gif", bytes_of("GIF"));

    LooseDirVfs loose;
    CHECK(loose.mount(root.string()) == VfsError::Ok);

    const Bytes pxp_shared = bytes_of("PXP-SHARED");
    const Bytes pxp_banner = bytes_of("PXP-BANNER-JPG");
    const Bytes pxp_only = bytes_of("PXP-ONLY");
    const Bytes pxp_bytes = build_pxp({
        {"data/shared.txt", pxp_shared, VfsAssetType::Raw, VfsCompression::None, 0},
        {"shared/banner.jpg", pxp_banner, VfsAssetType::TexPica, VfsCompression::None, 0},
        {"only_pxp/value.bin", pxp_only, VfsAssetType::Raw, VfsCompression::None, 0},
    });
    const fs::path pxp_path = tmp.path / "overlay.pxp";
    write_bytes(pxp_path, pxp_bytes);
    PxpArchiveVfs archive;
    CHECK(archive.open(pxp_path.string()) == VfsError::Ok);

    CompositeVfs composite;
    CHECK(composite.mount_count() == 0);
    CHECK(!composite.exists("data/loose_only.txt"));
    {
        Bytes empty_out;
        CHECK(composite.read_file("data/loose_only.txt", empty_out) == VfsError::NotFound);
        VfsEntry empty_st;
        CHECK(composite.stat("data/loose_only.txt", empty_st) == VfsError::NotFound);
        CHECK(composite.list_prefix("").empty());
        CHECK(composite.find_with_extensions("data/loose_only", {".txt"}).empty());
    }
    composite.mount(nullptr);
    CHECK(composite.mount_count() == 0);
    composite.mount(&composite);
    CHECK(composite.mount_count() == 0);
    composite.mount(&archive);
    composite.mount(&loose);
    CHECK(composite.mount_count() == 2);
    composite.clear();
    CHECK(composite.mount_count() == 0);
    composite.mount(&archive);
    composite.mount(&loose);
    CHECK(composite.mount_count() == 2);

    // Basic resolution & priority.
    CHECK(composite.exists("data/loose_only.txt"));
    CHECK(composite.exists("only_pxp/value.bin"));
    CHECK(composite.exists("DATA\\SHARED.TXT"));
    CHECK(!composite.exists("data/missing.txt"));
    CHECK(!composite.exists("../escape"));

    Bytes data;
    CHECK(composite.read_file("DATA\\SHARED.TXT", data) == VfsError::Ok);
    CHECK(data == pxp_shared);
    VfsEntry st;
    CHECK(composite.stat("data/shared.txt", st) == VfsError::Ok);
    CHECK(st.size == pxp_shared.size());
    CHECK(st.data_offset != 0);
    CHECK(composite.read_file("data/loose_only.txt", data) == VfsError::Ok);
    CHECK(data == bytes_of("LOOSE-ONLY"));
    CHECK(composite.stat("data/loose_only.txt", st) == VfsError::Ok);
    CHECK(st.data_offset == 0);
    CHECK(st.size == bytes_of("LOOSE-ONLY").size());
    CHECK(composite.read_file("only_loose/icon.gif", data) == VfsError::Ok);
    CHECK(data == bytes_of("GIF"));
    CHECK(composite.read_file("only_pxp/value.bin", data) == VfsError::Ok);
    CHECK(data == pxp_only);
    CHECK(composite.read_file("missing", data) == VfsError::NotFound);
    CHECK(composite.read_file("../bad", data) == VfsError::InvalidPath);
    CHECK(composite.stat("missing", st) == VfsError::NotFound);
    CHECK(composite.stat("../bad", st) == VfsError::InvalidPath);

    // find_with_extensions honours mount priority before extension order.
    const std::vector<std::string> image_exts = {".png", ".jpg", ".gif"};
    CHECK(composite.find_with_extensions("shared/banner", image_exts) == "shared/banner.jpg");
    CHECK(composite.find_with_extensions("only_loose/icon", image_exts) ==
          "only_loose/icon.gif");
    CHECK(composite.find_with_extensions("data/loose_only", {".txt"}) ==
          "data/loose_only.txt");
    CHECK(composite.find_with_extensions("shared/none", image_exts).empty());
    CHECK(composite.find_with_extensions("../shared/banner", image_exts).empty());
    // Case-insensitivity and backslash normalization in composite resolution.
    CHECK(composite.find_with_extensions("SHARED\\BANNER", image_exts) == "shared/banner.jpg");
    CHECK(composite.find_with_extensions("Shared\\Banner.PNG", {".png"}) == "shared/banner.png");
    CHECK(composite.find_with_extensions("DATA\\LOOSE_ONLY", {".txt"}) == "data/loose_only.txt");
    CHECK(composite.find_with_extensions("ONLY_LOOSE\\ICON", image_exts) == "only_loose/icon.gif");

    const IVfs* source = nullptr;
    CHECK(composite.stat_with_source("data/shared.txt", st, source) == VfsError::Ok);
    CHECK(source == &archive);
    CHECK(composite.stat_with_source("data/missing.txt", st, source) == VfsError::NotFound);
    CHECK(source == nullptr);

    // Reversed mount order flips priority.
    CompositeVfs reversed;
    reversed.mount(&loose);
    reversed.mount(&archive);
    CHECK(reversed.stat_with_source("data/shared.txt", st, source) == VfsError::Ok);
    CHECK(source == &loose);
    CHECK(reversed.find_with_extensions("shared/banner", image_exts) == "shared/banner.png");
    CHECK(reversed.find_with_extensions("SHARED\\BANNER", image_exts) == "shared/banner.png");
    CHECK(reversed.read_file("data/shared.txt", data) == VfsError::Ok);
    CHECK(data == bytes_of("LOOSE-SHARED-LONGER"));

    // list_prefix merges, dedupes and sorts deterministically.
    const std::vector<VfsEntry> all = composite.list_prefix("");
    const std::vector<std::string> expected = {
        "data/loose_only.txt",  "data/shared.txt",    "only_loose/icon.gif",
        "only_pxp/value.bin",   "shared/banner.jpg",  "shared/banner.png",
    };
    CHECK(all.size() == expected.size());
    for (std::size_t i = 0; i < all.size() && i < expected.size(); ++i) {
        CHECK(all[i].path == expected[i]);
    }
    for (const VfsEntry& e : all) {
        if (e.path == "data/shared.txt") {
            CHECK_MSG(e.size == pxp_shared.size(), "duplicate must resolve to highest-priority");
            CHECK(e.data_offset != 0);
        }
    }
    const std::vector<VfsEntry> data_entries = composite.list_prefix("presentation");
    CHECK(data_entries.empty());
    const std::vector<VfsEntry> prefix_data = composite.list_prefix("DATA/");
    CHECK(prefix_data.size() == 2);
    if (prefix_data.size() == 2) {
        CHECK(prefix_data[0].path == "data/loose_only.txt");
        CHECK(prefix_data[1].path == "data/shared.txt");
    }
    const std::vector<VfsEntry> prefix_shared = composite.list_prefix("shared");
    CHECK(prefix_shared.size() == 2);
    if (prefix_shared.size() == 2) {
        CHECK(prefix_shared[0].path == "shared/banner.jpg");
        CHECK(prefix_shared[1].path == "shared/banner.png");
    }
    CHECK(composite.list_prefix("../x").empty());
}

void test_multipage_lz4_tileset_batch_and_scroll() {
    TempDir tmp("pxpmultipage");
    // 10-page vertical tileset (256x10240 logical -> 1x10 pages of 256x1024 ETC1 = 128 KiB each,
    // 1.28 MiB total) mixing RLE solid runs (distance=1), repeated tile patterns (disjoint memcpy),
    // short-period overlap, and high-entropy literals across the 64 KiB sliding-window boundary.
    std::vector<TexPageSpec> pages;
    pages.reserve(10);
    for (int p = 0; p < 10; ++p) {
        Bytes texels;
        const std::size_t page_bytes = 256u * 1024u / 2u;  // 128 KiB per ETC1 page
        if (p % 4 == 0) {
            // Pure solid RLE (distance == 1 fast path)
            texels.assign(page_bytes, static_cast<std::uint8_t>(0x11u * (p + 1)));
        } else if (p % 4 == 1) {
            // Repeated 19-byte motif (overlapping/disjoint match fast path)
            texels.resize(page_bytes);
            for (std::size_t i = 0; i < page_bytes; ++i) {
                texels[i] = static_cast<std::uint8_t>(((i % 19u) * 13u + p * 7u) & 0xFFu);
            }
        } else if (p % 4 == 2) {
            // Cross-page match: repeats page (p - 2)'s motif with distinct header & tail
            texels = pattern_bytes(page_bytes, static_cast<std::uint8_t>(31 + p));
            std::fill(texels.begin() + 4096, texels.begin() + 73728, static_cast<std::uint8_t>(0xA5 ^ p));
        } else {
            // High-entropy literal-heavy page
            texels = pattern_bytes(page_bytes, static_cast<std::uint8_t>(73 + p * 3));
        }
        pages.push_back({256, 1024, 256, 1024, std::move(texels)});
    }
    const Bytes payload = build_tex_pica(
        256, 10240, static_cast<std::uint8_t>(PicaPixelFormat::Etc1), pages);
    const auto path = tmp.path / "tileset_10p.pxp";
    write_bytes(path, build_pxp({
        {"graphics/tilesets/tall_lz4", payload, VfsAssetType::TexPica, VfsCompression::Lz4, 0},
        {"graphics/tilesets/tall_raw", payload, VfsAssetType::TexPica, VfsCompression::None, 0},
    }));

    PxpArchiveVfs vfs;
    CHECK(vfs.open(path.string()) == VfsError::Ok);
    for (const char* key : {"graphics/tilesets/tall_lz4", "graphics/tilesets/tall_raw"}) {
        TexPicaMeta meta;
        CHECK(vfs.read_tex_pica_meta(key, meta) == VfsError::Ok);
        CHECK(meta.pages.size() == 10);
        if (meta.pages.size() != 10) continue;

        // 1. Out-of-order single-page scroll/eviction reloads.
        for (std::size_t idx : {9u, 0u, 7u, 4u, 9u, 2u}) {
            Bytes buf(meta.pages[idx].byte_size, 0);
            CHECK(vfs.read_tex_pica_page(key, meta.pages[idx], buf.data(), buf.size()) == VfsError::Ok);
            CHECK(buf == pages[idx].texels);
        }

        // 2. Single-pass read_tex_pica_pages with unsorted + duplicate page indices.
        const std::vector<std::size_t> req_order = {9, 2, 7, 0, 7, 5};
        std::vector<Bytes> out_bufs(req_order.size());
        std::vector<PxpArchiveVfs::TexPicaPageRequest> reqs(req_order.size());
        for (std::size_t i = 0; i < req_order.size(); ++i) {
            const auto& pg = meta.pages[req_order[i]];
            out_bufs[i].assign(pg.byte_size, 0);
            reqs[i] = {&pg, out_bufs[i].data(), out_bufs[i].size()};
        }
        CHECK(vfs.read_tex_pica_pages(key, reqs.data(), reqs.size()) == VfsError::Ok);
        for (std::size_t i = 0; i < req_order.size(); ++i) {
            CHECK(out_bufs[i] == pages[req_order[i]].texels);
        }

        // 3. Single-pass streaming visit_tex_pica_pages across all 10 pages (reversed input order).
        std::vector<const TexPicaPage*> ptrs;
        ptrs.reserve(10);
        for (int p = 9; p >= 0; --p) {
            ptrs.push_back(&meta.pages[static_cast<std::size_t>(p)]);
        }
        std::size_t visited = 0;
        std::vector<bool> seen(10, false);
        const VfsError verr = vfs.visit_tex_pica_pages(
            key, ptrs.data(), ptrs.size(),
            [&](std::size_t req_idx, const std::uint8_t* data, std::size_t sz) -> bool {
                const std::size_t orig_page = 9u - req_idx;
                if (sz != pages[orig_page].texels.size()) return false;
                if (std::memcmp(data, pages[orig_page].texels.data(), sz) != 0) return false;
                seen[orig_page] = true;
                ++visited;
                return true;
            });
        CHECK(verr == VfsError::Ok);
        CHECK(visited == 10);
        for (bool s : seen) CHECK(s);
    }

    // 4. Direct WindowReader near-64K ring-buffer wrap test (distance = 65530, length = 32).
    {
        Bytes big(70000, 0);
        for (std::size_t i = 0; i < 65536; ++i) {
            big[i] = static_cast<std::uint8_t>((i * 29u + 7u) & 0xFFu);
        }
        // Explicitly replicate bytes from offset (65536 - 65530) = 6 into offset 65536..65600
        // so the compressor/window encounters a match near the 64 KiB wrap boundary.
        for (std::size_t i = 0; i < 4464; ++i) {
            big[65536 + i] = big[6 + (i % 64)];
        }
        // Craft an explicit raw LZ4 block with a near-64K match (distance = 65530, len = 32)
        // starting right at output offset 65536 (window start=0, src_start=6 -> overlapping range!).
        Bytes raw_lz4;
        // Literal of 65536 bytes: token = 0xF0, extra len = 65536 - 15 = 65521 = 256*255 + 241
        raw_lz4.push_back(0xF0);
        std::size_t lit_rem = 65536 - 15;
        while (lit_rem >= 255) {
            raw_lz4.push_back(255);
            lit_rem -= 255;
        }
        raw_lz4.push_back(static_cast<std::uint8_t>(lit_rem));
        raw_lz4.insert(raw_lz4.end(), big.begin(), big.begin() + 65536);
        // Match offset = 65530 (0xFFFA little-endian), match len = 32 (min 4 + 15 + 13)
        //Wait: previous token had match nibble 0 -> match len = 4! Let's use match nibble 15!
        raw_lz4[0] = 0xFF;  // lit nibble 15, match nibble 15
        raw_lz4.push_back(static_cast<std::uint8_t>(65530 & 0xFF));
        raw_lz4.push_back(static_cast<std::uint8_t>((65530 >> 8) & 0xFF));
        raw_lz4.push_back(13);  // 4 + 15 + 13 = 32 bytes matched from [6..38) into [0..32)!
        // Final empty literal token
        raw_lz4.push_back(0x00);

        struct MemSrc {
            const Bytes& data;
            std::size_t pos = 0;
            bool read(std::uint8_t* dst, std::size_t n) {
                if (n > data.size() - pos) return false;
                std::memcpy(dst, data.data() + pos, n);
                pos += n;
                return true;
            }
        };
        MemSrc src{raw_lz4};
        Bytes history(lz4::kWindowSize, 0);
        lz4::WindowReader<MemSrc> reader(src, raw_lz4.size(), 65536 + 32, history.data());
        Bytes out(32, 0);
        CHECK(reader.read_at(65536, out.data(), out.size()));
        CHECK(reader.finish());
        for (std::size_t i = 0; i < 32; ++i) {
            CHECK(out[i] == big[6 + i]);
        }
    }
}

}  // namespace

int main() {
    test_path_helpers();
    test_lz4();
    test_lz4_window();
    test_loose_dir();
    test_rgssad();
    test_pxp();
    test_pxp_range_reads();
    test_texture_page_reads();
    test_multipage_lz4_tileset_batch_and_scroll();
    test_composite();

    if (g_failures > 0) {
        std::fprintf(stderr, "test_vfs: %d of %d checks failed.\n", g_failures, g_checks);
        return 1;
    }
    std::printf("PASS: test_vfs (%d checks)\n", g_checks);
    return 0;
}
