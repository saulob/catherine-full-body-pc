// The game's containers, read and rewritten in memory for the controller prompts: CRI CPK archives (header and table of
// contents, CRILAYLA entries), Atlus PAC and APK packs (APK members ZZZ1-compressed), SPR0 sprite sheets and DDS textures.
// The installed files are only ever read.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cfb::prompts {

using Bytes = std::vector<uint8_t>;

uint32_t Crc32(std::span<const uint8_t> bytes);

// Decompresses one CRILAYLA block as stored in a CPK entry; nothing with `error` set when it is malformed.
std::optional<Bytes> CrilaylaDecompress(std::span<const uint8_t> data, size_t max_size, std::string* error);

struct CpkEntry {
    std::string path;  // DirName/FileName
    uint32_t size = 0; // stored
    uint32_t extract_size = 0;
    uint64_t offset = 0; // in the archive
    size_t row = 0;
};

// One patch of a file as a reader of the overlaid archive sees it.
struct FilePatch {
    uint64_t offset = 0;
    Bytes data;
    std::string label; // the entry the bytes are, for the log
};

struct ArchiveOverlay {
    uint64_t length = 0;
    std::vector<FilePatch> patches;
};

class CpkArchive {
public:
    bool Open(const std::filesystem::path& file, std::string* error);
    const std::vector<CpkEntry>& entries() const { return entries_; }
    const CpkEntry* Find(std::string_view path) const; // case-insensitive
    uint64_t length() const { return length_; }
    // The entry's bytes, decompressed; nothing when unreadable or larger than `max_size`.
    std::optional<Bytes> Read(const CpkEntry& entry, size_t max_size, std::string* error) const;
    // The archive with these entries replaced: their data stored uncompressed past the end, aligned like the archive,
    // and their table of contents rows pointed at it. Nothing when an entry is missing or a value does not fit.
    std::optional<ArchiveOverlay> Overlay(std::span<const std::pair<std::string, const Bytes*>> replaced,
                                          std::string* error) const;

    struct Field {
        size_t pos = 0;
        int type = 0;
    };

private:
    std::filesystem::path file_;
    std::vector<CpkEntry> entries_;
    uint64_t length_ = 0, toc_pos_ = 0, toc_base_ = 0;
    uint32_t align_ = 0x800;
    bool toc_encrypted_ = false;
    Bytes toc_packet_; // decrypted
    std::vector<std::vector<std::pair<std::string, Field>>> toc_fields_;
};

struct Member {
    std::string name;
    size_t offset = 0, size = 0;
};

// Atlus PAC: 252-byte name, u32 size, data, each record aligned to 64 bytes.
std::optional<std::vector<Member>> PacMembers(std::span<const uint8_t> pac, std::string* error);
// APK: u32 version, u32 count, u32 table offset, u32 entry size, then 0xB0-byte entries (name, size at 0x80, offset at
// 0x98) with the members packed after the table.
std::optional<std::vector<Member>> ApkMembers(std::span<const uint8_t> apk, std::string* error);
// The APK with one member's stored bytes replaced; later members move.
std::optional<Bytes> ApkReplace(std::span<const uint8_t> apk, std::string_view member, std::span<const uint8_t> stored,
                                std::string* error);
// ZZZ1: zlib streams of 64 KiB chunks behind a chunk table.
bool IsZzz1(std::span<const uint8_t> data);
std::optional<Bytes> Zzz1Decompress(std::span<const uint8_t> data, size_t max_size, std::string* error);
Bytes Zzz1Compress(std::span<const uint8_t> data);

const Member* FindMember(const std::vector<Member>& members, std::string_view name); // case-insensitive

struct DdsInfo {
    uint32_t width = 0, height = 0, mips = 0;
    char fourcc[5] = {};
    size_t data_offset = 128;
};
std::optional<DdsInfo> ReadDds(std::span<const uint8_t> dds, std::string* error);

// The DDS of texture `id` inside an SPR0 sprite sheet: its offset and size within the sheet.
std::optional<std::pair<size_t, size_t>> SpdTexture(std::span<const uint8_t> spd, uint32_t id, std::string* error);

} // namespace cfb::prompts
