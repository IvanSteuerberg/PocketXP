// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "pocketxp/vfs/vfs.hpp"

namespace pocketxp {
namespace vfs {

enum class PicaPixelFormat : std::uint8_t {
    Etc1 = 0,
    Etc1A4 = 1,
    Rgba5551 = 2,
    Rgba4444 = 3,
    Rgba8888 = 4,
};

// TEX_PICA payload layout (little-endian, 16-byte header matching pal::TexPicaHeader & pxp-pack):
//   0x00: u16 orig_width
//   0x02: u16 orig_height
//   0x04: u16 page_count      (page_cols * page_rows)
//   0x06: u16 page_cols       (ceil(orig_width / page_stride_x))
//   0x08: u16 page_rows       (ceil(orig_height / page_stride_y))
//   0x0A: u16 page_stride_x   (1..1024, typically 1024)
//   0x0C: u16 page_stride_y   (1..1024, typically 1024)
//   0x0E: u8  pixel_format    (0=ETC1, 1=ETC1A4, 2=RGBA5551, 3=RGBA4444, 4=RGBA8888)
//   0x0F: u8  flags           (bit0=row_order_top_to_bottom, bit1=has_alpha,
//                              bit2=smooth_alpha, bit3=paginated)
//   followed by page_count pages in row-major grid order, each:
//     u16 page_w_pot, u16 page_h_pot, u16 logical_w, u16 logical_h,
//     u32 byte_size, then byte_size bytes of Morton-swizzled texels.
struct TexPicaPage {
    std::uint16_t page_w_pot = 0;
    std::uint16_t page_h_pot = 0;
    std::uint16_t logical_w = 0;
    std::uint16_t logical_h = 0;
    std::uint32_t byte_size = 0;
    // Offset of this page's texel bytes inside the decompressed payload.
    std::uint64_t payload_offset = 0;
};

struct TexPicaMeta {
    std::uint16_t orig_width = 0;
    std::uint16_t orig_height = 0;
    std::uint16_t page_count = 0;
    std::uint16_t page_cols = 0;
    std::uint16_t page_rows = 0;
    std::uint16_t page_stride_x = 0;
    std::uint16_t page_stride_y = 0;
    PicaPixelFormat pixel_format = PicaPixelFormat::Etc1;
    std::uint8_t flags = 0;
    std::vector<TexPicaPage> pages;  // row-major: index = row * page_cols + col
};

struct AdpcmChannelState {
    std::int16_t coefficients[16] = {};
    std::int16_t initial_predictor = 0;
    std::uint16_t initial_scale = 0;
};

// AUD_ADPCM payload layout (little-endian, tightly packed):
//   u32 sample_rate, u8 channels (1 or 2), u8 flags,
//   u32 total_samples, u32 loop_start, u32 loop_length,
//   per channel: 16 x i16 coefficients, i16 initial_predictor,
//                u16 initial_scale,
//   then interleaved ADPCM frame blocks to the end of the payload.
struct AudAdpcmMeta {
    std::uint32_t sample_rate = 0;
    std::uint8_t channels = 0;
    std::uint8_t flags = 0;
    std::uint32_t total_samples = 0;
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
    std::vector<AdpcmChannelState> channel_states;
    // Offset/size of the interleaved ADPCM frame blocks in the payload.
    std::uint64_t data_offset = 0;
    std::uint64_t data_size = 0;
};

// Read-only `.pxp` v1 container reader (see docs/specs/pxp-archive-format.md).
//
// Lookup is O(log N): binary search over the on-disk index sorted by 64-bit
// FNV-1a path hash, then a linear scan of the equal-hash range comparing the
// normalized path string to resolve hash collisions safely.
class PxpArchiveVfs final : public IVfs {
public:
    static constexpr std::uint32_t kHeaderSize = 64;
    static constexpr std::uint32_t kIndexEntrySize = 32;

    PxpArchiveVfs();
    ~PxpArchiveVfs() override;
    PxpArchiveVfs(const PxpArchiveVfs&) = delete;
    PxpArchiveVfs& operator=(const PxpArchiveVfs&) = delete;

    // Opens and validates the archive, loading the index and string table.
    VfsError open(const std::string& archive_path);
    void close() noexcept;

    bool is_open() const noexcept { return file_ != nullptr; }
    std::uint16_t version_major() const noexcept { return version_major_; }
    std::uint16_t version_minor() const noexcept { return version_minor_; }
    std::uint32_t archive_flags() const noexcept { return archive_flags_; }
    std::size_t entry_count() const noexcept { return records_.size(); }

    bool exists(const std::string& path) const override;
    VfsError stat(const std::string& path, VfsEntry& out) const override;
    VfsError read_file(const std::string& path, std::vector<std::uint8_t>& out) const override;
    // Reads (and decompresses if LZ4) `path` directly into a caller-provided buffer
    // of capacity `dst_capacity`, avoiding an intermediate full-size vector allocation.
    VfsError read_file_into(const std::string& path,
                            std::uint8_t* dst,
                            std::size_t dst_capacity,
                            std::size_t& out_size) const;
    // Reads a byte range from an uncompressed (Compression::None) entry without
    // allocating a full-file buffer. Returns Unsupported for compressed entries.
    VfsError read_slice(const std::string& path,
                        std::uint64_t offset,
                        std::uint8_t* dst,
                        std::size_t len,
                        std::size_t& out_read) const;
    std::vector<VfsEntry> list_prefix(const std::string& prefix) const override;

    struct TexPicaPageRequest {
        const TexPicaPage* page = nullptr;
        std::uint8_t* dst = nullptr;
        std::size_t capacity = 0;
    };

    // Load one range from a validated TEX_PICA descriptor. A compressed
    // entry replays only the prefix through that page with bounded history.
    VfsError read_tex_pica_page(const std::string& path, const TexPicaPage& page,
                                std::uint8_t* dst, std::size_t capacity) const;

    // Load multiple pages from a validated TEX_PICA descriptor in a single
    // forward LZ4 sliding-window pass (sorted internally by payload_offset).
    VfsError read_tex_pica_pages(const std::string& path,
                                 const TexPicaPageRequest* requests,
                                 std::size_t request_count) const;

    // Streams multiple pages from a validated TEX_PICA descriptor in a single
    // forward LZ4 sliding-window pass, reusing one page-sized scratch buffer so
    // peak memory stays bounded to a single page on 3DS.
    VfsError visit_tex_pica_pages(
        const std::string& path,
        const TexPicaPage* const* pages,
        std::size_t page_count,
        const std::function<bool(std::size_t request_index,
                                 const std::uint8_t* data,
                                 std::size_t size)>& visitor) const;

    // Parses the decompressed TEX_PICA payload of `path`.
    // Returns Unsupported when the entry is not TEX_PICA.
    VfsError read_tex_pica_meta(const std::string& path, TexPicaMeta& out) const;

    // Same validation for callers that already inflated into a scratch buffer.
    static VfsError parse_tex_pica_meta(const std::uint8_t* data, std::size_t size,
                                        TexPicaMeta& out);

    // Parses the decompressed AUD_ADPCM payload of `path`.
    // Returns Unsupported when the entry is not AUD_ADPCM.
    VfsError read_aud_adpcm_meta(const std::string& path, AudAdpcmMeta& out) const;

private:
    struct Record {
        std::uint64_t path_hash = 0;
        std::uint64_t data_offset = 0;
        std::uint32_t stored_size = 0;
        std::uint32_t uncompressed_size = 0;
        std::uint32_t name_offset = 0;
        std::uint8_t asset_type = 0;
        std::uint8_t compression = 0;
        std::uint16_t asset_flags = 0;
        std::string path;  // normalized logical path
    };

    const Record* lookup(const std::string& normalized_path, VfsError& err) const;
    VfsError resolve(const std::string& path, const Record*& out) const;
    VfsError read_record(const Record& record, std::vector<std::uint8_t>& out) const;
    static VfsEntry make_entry(const Record& record);

    mutable std::mutex io_mutex_;
    std::FILE* file_ = nullptr;
    std::uint16_t version_major_ = 0;
    std::uint16_t version_minor_ = 0;
    std::uint32_t archive_flags_ = 0;
    std::vector<Record> records_;
};

}  // namespace vfs
}  // namespace pocketxp
