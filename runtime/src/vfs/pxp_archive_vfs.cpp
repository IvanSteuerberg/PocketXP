// SPDX-License-Identifier: MIT
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "pocketxp/vfs/pxp_archive_vfs.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

#include "lz4_min.hpp"
#include "lz4_window.hpp"
#include "vfs_file_io.hpp"

namespace pocketxp {
namespace vfs {

namespace {

// Platform-safe memory bounds. The 3DS has 64-128 MiB of FCRAM shared with
// the game, so archive metadata and single-asset inflation are capped tightly.
#ifdef __3DS__
constexpr std::uint32_t kMaxEntryCount = 250000u;
constexpr std::uint64_t kMaxIndexBytes = 16ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kMaxStringsBytes = 16ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t kMaxUncompressedSize = 32u * 1024u * 1024u;
#else
constexpr std::uint32_t kMaxEntryCount = 1000000u;
constexpr std::uint64_t kMaxIndexBytes = 64ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kMaxStringsBytes = 64ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t kMaxUncompressedSize = 128u * 1024u * 1024u;
#endif
constexpr std::size_t kMaxPathLength = 4096;
constexpr std::uint16_t kMaxPageDimension = 1024;
constexpr std::uint16_t kMinPageDimension = 8;

bool is_pow2_page_dim(std::uint16_t v) noexcept {
    return v >= kMinPageDimension && v <= kMaxPageDimension && (v & (v - 1u)) == 0;
}

std::int16_t read_i16(const std::uint8_t* p) noexcept {
    const std::uint16_t raw = detail::read_le16(p);
    std::int16_t value = 0;
    std::memcpy(&value, &raw, sizeof(value));
    return value;
}

using detail::read_at;

// Release the file lock between refills so the audio thread can also seek.
struct BufferedInput {
    static constexpr std::size_t kChunk = 16384;
    std::FILE* file;
    std::mutex& mutex;
    std::uint64_t offset;
    std::size_t left;
    std::uint8_t* buffer;
    std::size_t cursor = 0;
    std::size_t valid = 0;
    bool io_error = false;

    bool read(std::uint8_t* dst, std::size_t size) {
        while (size) {
            if (cursor == valid) {
                if (!left) return false;
                const auto n = std::min(kChunk, left);
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (!detail::read_at(file, offset, buffer, n)) {
                        io_error = true;
                        return false;
                    }
                }
                offset += n;
                left -= n;
                valid = n;
                cursor = 0;
            }
            const auto take = std::min(size, valid - cursor);
            std::memcpy(dst, buffer + cursor, take);
            dst += take;
            cursor += take;
            size -= take;
        }
        return true;
    }
};

template<class Operation>
VfsError with_window(std::FILE* file, std::mutex& mutex, std::uint64_t offset,
                     std::size_t stored, std::size_t decoded, Operation operation) {
    std::unique_ptr<std::uint8_t[]> scratch(
        new (std::nothrow) std::uint8_t[lz4::kWindowSize + BufferedInput::kChunk]);
    if (!scratch) return VfsError::IoError;
    BufferedInput input{file, mutex, offset, stored, scratch.get() + lz4::kWindowSize};
    lz4::WindowReader<BufferedInput> reader(input, stored, decoded, scratch.get());
    if (operation(reader)) return VfsError::Ok;
    return input.io_error ? VfsError::IoError : VfsError::CorruptArchive;
}

// All three sources (memory, raw entries, LZ4 streams) use the same grid
// checks. Only the header and descriptors need to be copied into this parser.
template<class Read>
VfsError parse_texture(Read read, std::size_t size, TexPicaMeta& out) {
    out = TexPicaMeta{};
    std::uint8_t data[16]{};
    if (size < 16 || !read(0, data, 16)) return VfsError::CorruptArchive;
    TexPicaMeta meta;
    meta.orig_width = detail::read_le16(data + 0);
    meta.orig_height = detail::read_le16(data + 2);
    meta.page_count = detail::read_le16(data + 4);
    meta.page_cols = detail::read_le16(data + 6);
    meta.page_rows = detail::read_le16(data + 8);
    meta.page_stride_x = detail::read_le16(data + 10);
    meta.page_stride_y = detail::read_le16(data + 12);
    const std::uint8_t pixel_format = data[14];
    meta.flags = data[15];
    if (pixel_format > static_cast<std::uint8_t>(PicaPixelFormat::Rgba8888)) {
        return VfsError::CorruptArchive;
    }
    meta.pixel_format = static_cast<PicaPixelFormat>(pixel_format);
    if (meta.orig_width == 0 || meta.orig_height == 0 || meta.page_stride_x == 0 ||
        meta.page_stride_y == 0 || meta.page_stride_x > kMaxPageDimension ||
        meta.page_stride_y > kMaxPageDimension) {
        return VfsError::CorruptArchive;
    }
    const std::uint32_t expected_cols =
        (static_cast<std::uint32_t>(meta.orig_width) + meta.page_stride_x - 1u) /
        meta.page_stride_x;
    const std::uint32_t expected_rows =
        (static_cast<std::uint32_t>(meta.orig_height) + meta.page_stride_y - 1u) /
        meta.page_stride_y;
    if (meta.page_cols != expected_cols || meta.page_rows != expected_rows ||
        meta.page_count == 0 ||
        static_cast<std::uint32_t>(meta.page_count) != expected_cols * expected_rows) {
        return VfsError::CorruptArchive;
    }

    std::size_t pos = 16;
    if (meta.page_count > (size - pos) / 12) return VfsError::CorruptArchive;
    meta.pages.resize(meta.page_count);
    for (std::uint16_t i = 0; i < meta.page_count; ++i) {
        if (size - pos < 12) {
            return VfsError::CorruptArchive;
        }
        if (!read(pos, data, 12)) return VfsError::CorruptArchive;
        TexPicaPage& page = meta.pages[i];
        page.page_w_pot = detail::read_le16(data);
        page.page_h_pot = detail::read_le16(data + 2);
        page.logical_w = detail::read_le16(data + 4);
        page.logical_h = detail::read_le16(data + 6);
        page.byte_size = detail::read_le32(data + 8);
        pos += 12;
        if (!is_pow2_page_dim(page.page_w_pot) || !is_pow2_page_dim(page.page_h_pot)) {
            return VfsError::CorruptArchive;
        }
        // Logical size must match this page's cell in the pagination grid.
        const std::uint32_t col = i % meta.page_cols;
        const std::uint32_t row = i / meta.page_cols;
        const std::uint32_t expect_w = std::min<std::uint32_t>(
            meta.page_stride_x, meta.orig_width - col * meta.page_stride_x);
        const std::uint32_t expect_h = std::min<std::uint32_t>(
            meta.page_stride_y, meta.orig_height - row * meta.page_stride_y);
        if (page.logical_w != expect_w || page.logical_h != expect_h ||
            page.logical_w > page.page_w_pot || page.logical_h > page.page_h_pot) {
            return VfsError::CorruptArchive;
        }
        if (static_cast<std::size_t>(page.byte_size) > size - pos) {
            return VfsError::CorruptArchive;
        }
        page.payload_offset = pos;
        pos += page.byte_size;
    }
    out = std::move(meta);
    return VfsError::Ok;
}

}  // namespace

PxpArchiveVfs::PxpArchiveVfs() = default;

PxpArchiveVfs::~PxpArchiveVfs() {
    close();
}

void PxpArchiveVfs::close() noexcept {
    if (file_ != nullptr) {
        std::fclose(file_);
        file_ = nullptr;
    }
    records_.clear();
    version_major_ = 0;
    version_minor_ = 0;
    archive_flags_ = 0;
}

VfsError PxpArchiveVfs::open(const std::string& archive_path) {
    close();
    if (archive_path.empty()) {
        return VfsError::InvalidPath;
    }

    std::FILE* file = std::fopen(archive_path.c_str(), "rb");
    if (file == nullptr) {
        return VfsError::IoError;
    }
    std::uint64_t file_length = 0;
    if (!detail::file_length(file, file_length)) {
        std::fclose(file);
        return VfsError::IoError;
    }

    const auto fail = [&](VfsError err) {
        std::fclose(file);
        return err;
    };

    if (file_length < kHeaderSize) {
        return fail(VfsError::CorruptArchive);
    }

    std::uint8_t header[kHeaderSize];
    if (std::fread(header, 1, sizeof(header), file) != sizeof(header)) {
        return fail(VfsError::IoError);
    }
    if (std::memcmp(header, "PXP1", 4) != 0) {
        return fail(VfsError::CorruptArchive);
    }
    const std::uint16_t version_major = detail::read_le16(header + 4);
    const std::uint16_t version_minor = detail::read_le16(header + 6);
    if (version_major != 1) {
        return fail(VfsError::Unsupported);
    }
    const std::uint32_t archive_flags = detail::read_le32(header + 8);
    const std::uint32_t entry_count = detail::read_le32(header + 12);
    const std::uint64_t index_offset = detail::read_le64(header + 16);
    const std::uint64_t strings_offset = detail::read_le64(header + 24);
    const std::uint64_t strings_size = detail::read_le64(header + 32);

    // Index table bounds.
    if (index_offset < kHeaderSize || index_offset > file_length) {
        return fail(VfsError::CorruptArchive);
    }
    if (entry_count > kMaxEntryCount) {
        return fail(VfsError::CorruptArchive);
    }
    const std::uint64_t index_bytes = static_cast<std::uint64_t>(entry_count) * kIndexEntrySize;
    if (index_bytes > kMaxIndexBytes || index_bytes > file_length - index_offset) {
        return fail(VfsError::CorruptArchive);
    }

    // String table bounds.
    if (strings_offset > file_length || strings_size > file_length - strings_offset ||
        strings_size > kMaxStringsBytes) {
        return fail(VfsError::CorruptArchive);
    }

    std::vector<std::uint8_t> index_raw(static_cast<std::size_t>(index_bytes));
    if (!read_at(file, index_offset, index_raw.data(), index_raw.size())) {
        return fail(VfsError::IoError);
    }
    std::string strings(static_cast<std::size_t>(strings_size), '\0');
    if (strings_size > 0 &&
        !read_at(file, strings_offset, reinterpret_cast<std::uint8_t*>(&strings[0]),
                 static_cast<std::size_t>(strings_size))) {
        return fail(VfsError::IoError);
    }

    std::vector<Record> records;
    records.reserve(entry_count);
    for (std::uint32_t i = 0; i < entry_count; ++i) {
        const std::uint8_t* p = index_raw.data() + static_cast<std::size_t>(i) * kIndexEntrySize;
        Record rec;
        rec.path_hash = detail::read_le64(p + 0);
        rec.data_offset = detail::read_le64(p + 8);
        rec.stored_size = detail::read_le32(p + 16);
        rec.uncompressed_size = detail::read_le32(p + 20);
        rec.name_offset = detail::read_le32(p + 24);
        rec.asset_type = p[28];
        rec.compression = p[29];
        rec.asset_flags = detail::read_le16(p + 30);

        if (!records.empty() && rec.path_hash < records.back().path_hash) {
            return fail(VfsError::CorruptArchive);  // index must be sorted
        }
        if (rec.asset_type > static_cast<std::uint8_t>(VfsAssetType::ScriptPatch)) {
            return fail(VfsError::CorruptArchive);
        }
        if (rec.compression > static_cast<std::uint8_t>(VfsCompression::Lz4)) {
            return fail(VfsError::Unsupported);
        }
        if (rec.data_offset > file_length ||
            static_cast<std::uint64_t>(rec.stored_size) > file_length - rec.data_offset) {
            return fail(VfsError::CorruptArchive);
        }
        if (rec.compression == static_cast<std::uint8_t>(VfsCompression::None)) {
            if (rec.uncompressed_size != rec.stored_size) {
                return fail(VfsError::CorruptArchive);
            }
        } else if (rec.uncompressed_size > kMaxUncompressedSize) {
            return fail(VfsError::CorruptArchive);
        }

        // Resolve the path from the null-terminated string table.
        if (rec.name_offset >= strings_size) {
            return fail(VfsError::CorruptArchive);
        }
        const char* start = strings.data() + rec.name_offset;
        const std::size_t avail = static_cast<std::size_t>(strings_size - rec.name_offset);
        const void* nul = std::memchr(start, '\0', avail);
        if (nul == nullptr) {
            return fail(VfsError::CorruptArchive);
        }
        const std::size_t raw_len = static_cast<std::size_t>(
            static_cast<const char*>(nul) - start);
        if (raw_len == 0 || raw_len > kMaxPathLength) {
            return fail(VfsError::CorruptArchive);
        }
        const std::string raw_path(start, raw_len);
        if (!normalize_vfs_path(raw_path, rec.path)) {
            return fail(VfsError::CorruptArchive);
        }
        if (fnv1a_64(rec.path) != rec.path_hash) {
            return fail(VfsError::CorruptArchive);  // index hash must match the path
        }
        records.push_back(std::move(rec));
    }

    file_ = file;
    version_major_ = version_major;
    version_minor_ = version_minor;
    archive_flags_ = archive_flags;
    records_ = std::move(records);
    return VfsError::Ok;
}

const PxpArchiveVfs::Record* PxpArchiveVfs::lookup(const std::string& normalized_path,
                                                   VfsError& err) const {
    err = VfsError::NotFound;
    if (file_ == nullptr) {
        return nullptr;
    }
    const std::uint64_t hash = fnv1a_64(normalized_path);
    std::size_t lo = 0;
    std::size_t hi = records_.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (records_[mid].path_hash < hash) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == records_.size() || records_[lo].path_hash != hash) {
        return nullptr;
    }
    // Equal-hash range: verify the full normalized path to survive collisions.
    for (std::size_t i = lo; i < records_.size() && records_[i].path_hash == hash; ++i) {
        if (records_[i].path == normalized_path) {
            err = VfsError::Ok;
            return &records_[i];
        }
    }
    return nullptr;
}

VfsError PxpArchiveVfs::resolve(const std::string& path, const Record*& out) const {
    out = nullptr;
    if (file_ == nullptr) {
        return VfsError::NotFound;
    }
    std::string norm;
    if (!normalize_vfs_path(path, norm)) {
        return VfsError::InvalidPath;
    }
    VfsError err = VfsError::NotFound;
    out = lookup(norm, err);
    return err;
}

VfsEntry PxpArchiveVfs::make_entry(const Record& record) {
    VfsEntry out;
    out.path = record.path;
    out.size = record.uncompressed_size;
    out.asset_type = static_cast<VfsAssetType>(record.asset_type);
    out.compression = static_cast<VfsCompression>(record.compression);
    out.flags = record.asset_flags;
    out.data_offset = record.data_offset;
    out.stored_size = record.stored_size;
    return out;
}

VfsError PxpArchiveVfs::read_record(const Record& record,
                                    std::vector<std::uint8_t>& out) const {
    out.clear();
    std::vector<std::uint8_t> raw(record.stored_size);
    if (record.stored_size > 0) {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!read_at(file_, record.data_offset, raw.data(), record.stored_size)) {
            return VfsError::IoError;
        }
    }
    if (record.compression == static_cast<std::uint8_t>(VfsCompression::None)) {
        if (raw.size() != record.uncompressed_size) {
            return VfsError::CorruptArchive;
        }
        out = std::move(raw);
        return VfsError::Ok;
    }
    if (record.compression == static_cast<std::uint8_t>(VfsCompression::Lz4)) {
        if (!lz4::decompress_block(raw.data(), raw.size(), out, record.uncompressed_size)) {
            return VfsError::CorruptArchive;
        }
        return VfsError::Ok;
    }
    return VfsError::Unsupported;
}

bool PxpArchiveVfs::exists(const std::string& path) const {
    const Record* rec = nullptr;
    return resolve(path, rec) == VfsError::Ok && rec != nullptr;
}

VfsError PxpArchiveVfs::stat(const std::string& path, VfsEntry& out) const {
    out = VfsEntry{};
    const Record* rec = nullptr;
    const VfsError err = resolve(path, rec);
    if (err != VfsError::Ok || rec == nullptr) {
        return err == VfsError::Ok ? VfsError::NotFound : err;
    }
    out = make_entry(*rec);
    return VfsError::Ok;
}

VfsError PxpArchiveVfs::read_file(const std::string& path,
                                  std::vector<std::uint8_t>& out) const {
    out.clear();
    const Record* rec = nullptr;
    const VfsError err = resolve(path, rec);
    if (err != VfsError::Ok || rec == nullptr) {
        return err == VfsError::Ok ? VfsError::NotFound : err;
    }
    return read_record(*rec, out);
}

VfsError PxpArchiveVfs::read_file_into(const std::string& path,
                                       std::uint8_t* dst,
                                       std::size_t dst_capacity,
                                       std::size_t& out_size) const {
    out_size = 0;
    const Record* rec = nullptr;
    const VfsError err = resolve(path, rec);
    if (err != VfsError::Ok || rec == nullptr) {
        return err == VfsError::Ok ? VfsError::NotFound : err;
    }
    if (rec->uncompressed_size > dst_capacity || (rec->uncompressed_size > 0 && dst == nullptr)) {
        return VfsError::Unsupported;
    }
    if (rec->compression == static_cast<std::uint8_t>(VfsCompression::None)) {
        if (rec->stored_size != rec->uncompressed_size) {
            return VfsError::CorruptArchive;
        }
        if (rec->stored_size > 0) {
            std::lock_guard<std::mutex> lock(io_mutex_);
            if (!read_at(file_, rec->data_offset, dst, rec->stored_size)) {
                return VfsError::IoError;
            }
        }
        out_size = rec->uncompressed_size;
        return VfsError::Ok;
    }
    if (rec->compression == static_cast<std::uint8_t>(VfsCompression::Lz4)) {
        // Avoid a second large allocation on the fragmented 3DS heap.
        if (rec->stored_size > 128u * 1024u) {
            const auto result = with_window(file_, io_mutex_, rec->data_offset,
                                            rec->stored_size, rec->uncompressed_size,
                                            [&](auto& reader) {
                return reader.read_at(0, dst, rec->uncompressed_size) && reader.finish();
            });
            if (result == VfsError::Ok) out_size = rec->uncompressed_size;
            return result;
        }
        std::unique_ptr<std::uint8_t[]> raw;
        if (rec->stored_size) {
            raw.reset(new (std::nothrow) std::uint8_t[rec->stored_size]);
            if (!raw) return VfsError::IoError;
            std::lock_guard<std::mutex> lock(io_mutex_);
            if (!read_at(file_, rec->data_offset, raw.get(), rec->stored_size)) {
                return VfsError::IoError;
            }
        }
        std::size_t actual = 0;
        if (!lz4::decompress_block(raw.get(), rec->stored_size, dst, rec->uncompressed_size, actual) ||
            actual != rec->uncompressed_size) {
            return VfsError::CorruptArchive;
        }
        out_size = actual;
        return VfsError::Ok;
    }
    return VfsError::Unsupported;
}

VfsError PxpArchiveVfs::read_slice(const std::string& path,
                                   std::uint64_t offset,
                                   std::uint8_t* dst,
                                   std::size_t len,
                                   std::size_t& out_read) const {
    out_read = 0;
    const Record* rec = nullptr;
    const VfsError err = resolve(path, rec);
    if (err != VfsError::Ok || rec == nullptr) {
        return err == VfsError::Ok ? VfsError::NotFound : err;
    }
    if (rec->compression != static_cast<std::uint8_t>(VfsCompression::None) ||
        rec->stored_size != rec->uncompressed_size) {
        return VfsError::Unsupported;
    }
    if (offset >= rec->uncompressed_size || len == 0) {
        return VfsError::Ok;
    }
    const std::size_t avail = static_cast<std::size_t>(rec->uncompressed_size - offset);
    const std::size_t to_read = std::min(len, avail);
    if (dst == nullptr) {
        return VfsError::InvalidPath;
    }
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (!read_at(file_, rec->data_offset + offset, dst, to_read)) {
        return VfsError::IoError;
    }
    out_read = to_read;
    return VfsError::Ok;
}

std::vector<VfsEntry> PxpArchiveVfs::list_prefix(const std::string& prefix) const {
    std::vector<VfsEntry> results;
    if (file_ == nullptr) {
        return results;
    }
    std::string norm_prefix;
    const bool all = prefix.empty();
    if (!all && !normalize_vfs_path(prefix, norm_prefix)) {
        return results;
    }
    if (all) {
        results.reserve(records_.size());
    }
    for (const Record& rec : records_) {
        bool match = all;
        if (!all) {
            if (rec.path == norm_prefix) {
                match = true;
            } else if (rec.path.size() > norm_prefix.size() &&
                       rec.path.compare(0, norm_prefix.size(), norm_prefix) == 0 &&
                       rec.path[norm_prefix.size()] == '/') {
                match = true;
            }
        }
        if (match) {
            results.push_back(make_entry(rec));
        }
    }
    std::sort(results.begin(), results.end(),
              [](const VfsEntry& a, const VfsEntry& b) { return a.path < b.path; });
    return results;
}

VfsError PxpArchiveVfs::read_tex_pica_meta(const std::string& path, TexPicaMeta& out) const {
    out = TexPicaMeta{};
    const Record* rec = nullptr;
    VfsError err = resolve(path, rec);
    if (err != VfsError::Ok || rec == nullptr) {
        return err == VfsError::Ok ? VfsError::NotFound : err;
    }
    if (rec->asset_type != static_cast<std::uint8_t>(VfsAssetType::TexPica)) {
        return VfsError::Unsupported;
    }
    if (rec->compression == static_cast<std::uint8_t>(VfsCompression::None)) {
        bool io_error = false;
        auto read = [&](std::size_t offset, std::uint8_t* dst, std::size_t n) {
            std::lock_guard<std::mutex> lock(io_mutex_);
            io_error = !read_at(file_, rec->data_offset + offset, dst, n);
            return !io_error;
        };
        err = parse_texture(read, rec->uncompressed_size, out);
        return io_error ? VfsError::IoError : err;
    }

    TexPicaMeta meta;
    err = with_window(file_, io_mutex_, rec->data_offset, rec->stored_size, rec->uncompressed_size,
                      [&](auto& reader) {
        auto read = [&](std::size_t offset, std::uint8_t* dst, std::size_t n) {
            return reader.read_at(offset, dst, n);
        };
        return parse_texture(read, rec->uncompressed_size, meta) == VfsError::Ok && reader.finish();
    });
    if (err == VfsError::Ok) out = std::move(meta);
    return err;
}

VfsError PxpArchiveVfs::parse_tex_pica_meta(const std::uint8_t* data, std::size_t size,
                                             TexPicaMeta& out) {
    auto read = [data](std::size_t offset, std::uint8_t* dst, std::size_t n) {
        if (!data) return false;
        std::memcpy(dst, data + offset, n);
        return true;
    };
    return parse_texture(read, size, out);
}

VfsError PxpArchiveVfs::read_tex_pica_page(const std::string& path, const TexPicaPage& page,
                                            std::uint8_t* dst, std::size_t capacity) const {
    const Record* rec = nullptr;
    const auto err = resolve(path, rec);
    if (err != VfsError::Ok || !rec) return err == VfsError::Ok ? VfsError::NotFound : err;
    if (rec->asset_type != static_cast<std::uint8_t>(VfsAssetType::TexPica) ||
        !dst || !page.byte_size || page.byte_size > capacity) {
        return VfsError::Unsupported;
    }
    if (page.payload_offset > rec->uncompressed_size ||
        page.byte_size > rec->uncompressed_size - page.payload_offset) {
        return VfsError::CorruptArchive;
    }
    if (rec->compression == static_cast<std::uint8_t>(VfsCompression::None)) {
        std::lock_guard<std::mutex> lock(io_mutex_);
        return read_at(file_, rec->data_offset + page.payload_offset, dst, page.byte_size)
                   ? VfsError::Ok : VfsError::IoError;
    }
    return with_window(file_, io_mutex_, rec->data_offset, rec->stored_size, rec->uncompressed_size,
                       [&](auto& reader) {
        return reader.read_at(static_cast<std::size_t>(page.payload_offset), dst, page.byte_size);
    });
}

VfsError PxpArchiveVfs::read_tex_pica_pages(const std::string& path,
                                            const TexPicaPageRequest* requests,
                                            std::size_t request_count) const {
    if (request_count == 0) {
        return VfsError::Ok;
    }
    if (!requests) {
        return VfsError::Unsupported;
    }
    const Record* rec = nullptr;
    const auto err = resolve(path, rec);
    if (err != VfsError::Ok || !rec) return err == VfsError::Ok ? VfsError::NotFound : err;
    if (rec->asset_type != static_cast<std::uint8_t>(VfsAssetType::TexPica)) {
        return VfsError::Unsupported;
    }

    std::vector<std::size_t> order(request_count);
    for (std::size_t i = 0; i < request_count; ++i) {
        order[i] = i;
        const auto& req = requests[i];
        if (!req.page || !req.dst || !req.page->byte_size || req.page->byte_size > req.capacity) {
            return VfsError::Unsupported;
        }
        if (req.page->payload_offset > rec->uncompressed_size ||
            req.page->byte_size > rec->uncompressed_size - req.page->payload_offset) {
            return VfsError::CorruptArchive;
        }
    }

    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return requests[a].page->payload_offset < requests[b].page->payload_offset;
    });

    if (rec->compression == static_cast<std::uint8_t>(VfsCompression::None)) {
        for (std::size_t idx : order) {
            const auto& req = requests[idx];
            std::lock_guard<std::mutex> lock(io_mutex_);
            if (!read_at(file_, rec->data_offset + req.page->payload_offset,
                         req.dst, req.page->byte_size)) {
                return VfsError::IoError;
            }
        }
        return VfsError::Ok;
    }

    // Verify requests do not overlap (required by strictly monotonic WindowReader).
    for (std::size_t k = 1; k < order.size(); ++k) {
        const auto& prev = *requests[order[k - 1]].page;
        const auto& cur = *requests[order[k]].page;
        if (prev.payload_offset == cur.payload_offset && prev.byte_size == cur.byte_size) {
            continue;
        }
        if (prev.payload_offset + prev.byte_size > cur.payload_offset) {
            return VfsError::Unsupported;
        }
    }

    return with_window(file_, io_mutex_, rec->data_offset, rec->stored_size, rec->uncompressed_size,
                       [&](auto& reader) {
        for (std::size_t k = 0; k < order.size(); ++k) {
            const auto& req = requests[order[k]];
            if (k > 0) {
                const auto& prev_req = requests[order[k - 1]];
                if (prev_req.page->payload_offset == req.page->payload_offset &&
                    prev_req.page->byte_size == req.page->byte_size) {
                    std::memcpy(req.dst, prev_req.dst, req.page->byte_size);
                    continue;
                }
            }
            if (!reader.read_at(static_cast<std::size_t>(req.page->payload_offset),
                                req.dst, req.page->byte_size)) {
                return false;
            }
        }
        return true;
    });
}

VfsError PxpArchiveVfs::visit_tex_pica_pages(
    const std::string& path,
    const TexPicaPage* const* pages,
    std::size_t page_count,
    const std::function<bool(std::size_t request_index,
                             const std::uint8_t* data,
                             std::size_t size)>& visitor) const {
    if (page_count == 0) {
        return VfsError::Ok;
    }
    if (!pages || !visitor) {
        return VfsError::Unsupported;
    }
    const Record* rec = nullptr;
    const auto err = resolve(path, rec);
    if (err != VfsError::Ok || !rec) return err == VfsError::Ok ? VfsError::NotFound : err;
    if (rec->asset_type != static_cast<std::uint8_t>(VfsAssetType::TexPica)) {
        return VfsError::Unsupported;
    }

    std::vector<std::size_t> order(page_count);
    std::size_t max_page_bytes = 0;
    for (std::size_t i = 0; i < page_count; ++i) {
        order[i] = i;
        const TexPicaPage* p = pages[i];
        if (!p || !p->byte_size) {
            return VfsError::Unsupported;
        }
        if (p->payload_offset > rec->uncompressed_size ||
            p->byte_size > rec->uncompressed_size - p->payload_offset) {
            return VfsError::CorruptArchive;
        }
        if (p->byte_size > max_page_bytes) {
            max_page_bytes = p->byte_size;
        }
    }

    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return pages[a]->payload_offset < pages[b]->payload_offset;
    });

    std::unique_ptr<std::uint8_t[]> scratch(new (std::nothrow) std::uint8_t[max_page_bytes]);
    if (!scratch) {
        return VfsError::IoError;
    }

    if (rec->compression == static_cast<std::uint8_t>(VfsCompression::None)) {
        for (std::size_t idx : order) {
            const TexPicaPage* p = pages[idx];
            {
                std::lock_guard<std::mutex> lock(io_mutex_);
                if (!read_at(file_, rec->data_offset + p->payload_offset,
                             scratch.get(), p->byte_size)) {
                    return VfsError::IoError;
                }
            }
            if (!visitor(idx, scratch.get(), p->byte_size)) {
                return VfsError::IoError;
            }
        }
        return VfsError::Ok;
    }

    for (std::size_t k = 1; k < order.size(); ++k) {
        const TexPicaPage* prev = pages[order[k - 1]];
        const TexPicaPage* cur = pages[order[k]];
        if (prev->payload_offset == cur->payload_offset && prev->byte_size == cur->byte_size) {
            continue;
        }
        if (prev->payload_offset + prev->byte_size > cur->payload_offset) {
            return VfsError::Unsupported;
        }
    }

    bool visitor_aborted = false;
    const VfsError res = with_window(
        file_, io_mutex_, rec->data_offset, rec->stored_size, rec->uncompressed_size,
        [&](auto& reader) {
            for (std::size_t k = 0; k < order.size(); ++k) {
                const std::size_t idx = order[k];
                const TexPicaPage* p = pages[idx];
                const bool same_as_prev =
                    k > 0 &&
                    pages[order[k - 1]]->payload_offset == p->payload_offset &&
                    pages[order[k - 1]]->byte_size == p->byte_size;
                if (!same_as_prev &&
                    !reader.read_at(static_cast<std::size_t>(p->payload_offset),
                                    scratch.get(), p->byte_size)) {
                    return false;
                }
                if (!visitor(idx, scratch.get(), p->byte_size)) {
                    visitor_aborted = true;
                    return false;
                }
            }
            return true;
        });
    return visitor_aborted ? VfsError::IoError : res;
}

VfsError PxpArchiveVfs::read_aud_adpcm_meta(const std::string& path, AudAdpcmMeta& out) const {
    out = AudAdpcmMeta{};
    const Record* rec = nullptr;
    VfsError err = resolve(path, rec);
    if (err != VfsError::Ok || rec == nullptr) {
        return err == VfsError::Ok ? VfsError::NotFound : err;
    }
    if (rec->asset_type != static_cast<std::uint8_t>(VfsAssetType::AudAdpcm)) {
        return VfsError::Unsupported;
    }
    std::vector<std::uint8_t> payload;
    err = read_record(*rec, payload);
    if (err != VfsError::Ok) {
        return err;
    }
    if (payload.size() < 18) {
        return VfsError::CorruptArchive;
    }
    const std::uint8_t* data = payload.data();
    AudAdpcmMeta meta;
    meta.sample_rate = detail::read_le32(data + 0);
    meta.channels = data[4];
    meta.flags = data[5];
    meta.total_samples = detail::read_le32(data + 6);
    meta.loop_start = detail::read_le32(data + 10);
    meta.loop_length = detail::read_le32(data + 14);
    if (meta.channels != 1 && meta.channels != 2) {
        return VfsError::CorruptArchive;
    }

    const std::size_t state_bytes = static_cast<std::size_t>(meta.channels) * 36u;
    std::size_t pos = 18;
    if (payload.size() - pos < state_bytes) {
        return VfsError::CorruptArchive;
    }
    meta.channel_states.resize(meta.channels);
    for (std::uint8_t ch = 0; ch < meta.channels; ++ch) {
        AdpcmChannelState& state = meta.channel_states[ch];
        for (int i = 0; i < 16; ++i) {
            state.coefficients[i] = read_i16(data + pos);
            pos += 2;
        }
        state.initial_predictor = read_i16(data + pos);
        pos += 2;
        state.initial_scale = detail::read_le16(data + pos);
        pos += 2;
    }
    meta.data_offset = pos;
    meta.data_size = payload.size() - pos;
    out = std::move(meta);
    return VfsError::Ok;
}

}  // namespace vfs
}  // namespace pocketxp
