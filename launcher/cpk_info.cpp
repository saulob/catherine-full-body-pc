#include "cpk_info.h"

#include <algorithm>
#include <cstring>

namespace cfb {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint8_t kStorageMask = 0xF0, kStorageConstant = 0x30, kStoragePerRow = 0x50;
constexpr uint8_t kTypeMask = 0x0F, kTypeString = 0x0A, kTypeData = 0x0B;
constexpr size_t kTypeSizes[] = {1, 1, 2, 2, 4, 4, 8, 8, 4};
constexpr size_t kMaxColumns = 256;
constexpr size_t kMaxString = 512;

uint16_t Be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t Be32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
}
uint64_t Be64(const uint8_t* p) { return uint64_t(Be32(p)) << 32 | Be32(p + 4); }
uint64_t Le64(const uint8_t* p) {
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) {
        value = value << 8 | p[i];
    }
    return value;
}

// The XOR CRI applies to some @UTF packets; it is its own inverse.
void CryptUtf(Bytes& packet) {
    uint32_t m = 0x5F;
    for (uint8_t& b : packet) {
        b ^= uint8_t(m);
        m = (m * 0x15) & 0xFF;
    }
}

uint64_t Number(const uint8_t* p, uint8_t type) {
    switch (type) {
    case 0: case 1: return p[0];
    case 2: case 3: return Be16(p);
    case 4: case 5: case 8: return Be32(p);
    case 6: case 7: return Be64(p);
    }
    return 0;
}

struct Column {
    std::string name;
    uint8_t flags = 0;
};

struct UtfTable {
    Bytes packet;
    bool encrypted = false;
    size_t strings = 0;
    std::vector<Column> columns;
    std::vector<std::vector<std::pair<std::string, uint64_t>>> numbers;
    std::vector<std::vector<std::pair<std::string, std::string>>> texts;

    bool StringAt(uint64_t offset, std::string& out) const {
        if (offset > packet.size() - strings) {
            return false;
        }
        const size_t start = strings + size_t(offset);
        const size_t limit = std::min(packet.size(), start + kMaxString);
        const auto end = std::find(packet.begin() + std::ptrdiff_t(start), packet.begin() + std::ptrdiff_t(limit), uint8_t(0));
        if (end == packet.begin() + std::ptrdiff_t(limit)) {
            return false;
        }
        out.assign(packet.begin() + std::ptrdiff_t(start), end);
        return true;
    }

    // One field at `pos` of a column; constants are read once, per-row fields within their row.
    bool Field(size_t& pos, size_t end, const Column& column, std::vector<std::pair<std::string, uint64_t>>& numbers_out,
               std::vector<std::pair<std::string, std::string>>& texts_out) const {
        const uint8_t type = column.flags & kTypeMask;
        const size_t size = type == kTypeString ? 4 : type == kTypeData ? 8 : type <= 8 ? kTypeSizes[type] : 0;
        if (size == 0 || pos > end || size > end - pos) {
            return false;
        }
        const uint8_t* p = packet.data() + pos;
        if (type == kTypeString) {
            std::string text;
            if (!StringAt(Be32(p), text)) {
                return false;
            }
            texts_out.emplace_back(column.name, std::move(text));
        } else if (type != kTypeData) {
            numbers_out.emplace_back(column.name, Number(p, type));
        }
        pos += size;
        return true;
    }

    std::string Parse(Bytes bytes) {
        packet = std::move(bytes);
        if (packet.size() < 32) {
            return "@UTF packet too short";
        }
        if (std::memcmp(packet.data(), "@UTF", 4) != 0) {
            CryptUtf(packet);
            encrypted = true;
            if (std::memcmp(packet.data(), "@UTF", 4) != 0) {
                return "not a @UTF table";
            }
        }
        const uint8_t* p = packet.data();
        const uint64_t rows_at = uint64_t(Be32(p + 8)) + 8;
        strings = size_t(Be32(p + 12)) + 8;
        const uint16_t column_count = Be16(p + 24), row_size = Be16(p + 26);
        const uint32_t row_count = Be32(p + 28);
        if (strings > packet.size() || rows_at > packet.size() || column_count > kMaxColumns || row_count > kMaxCpkRows ||
            uint64_t(row_size) * row_count > packet.size() - rows_at) {
            return "@UTF offsets out of range";
        }
        size_t pos = 32;
        std::vector<std::pair<std::string, uint64_t>> constant_numbers;
        std::vector<std::pair<std::string, std::string>> constant_texts;
        for (uint16_t c = 0; c < column_count; ++c) {
            if (pos + 5 > packet.size()) {
                return "@UTF column table truncated";
            }
            Column column;
            column.flags = p[pos];
            if (!StringAt(Be32(p + pos + 1), column.name)) {
                return "@UTF column name out of range";
            }
            pos += 5;
            if ((column.flags & kStorageMask) == kStorageConstant &&
                !Field(pos, packet.size(), column, constant_numbers, constant_texts)) {
                return "@UTF constant column '" + column.name + "' out of range";
            }
            columns.push_back(std::move(column));
        }
        numbers.assign(row_count, constant_numbers);
        texts.assign(row_count, constant_texts);
        for (uint32_t r = 0; r < row_count; ++r) {
            size_t at = size_t(rows_at) + size_t(r) * row_size;
            const size_t end = at + row_size;
            for (const Column& column : columns) {
                if ((column.flags & kStorageMask) == kStoragePerRow && !Field(at, end, column, numbers[r], texts[r])) {
                    return "@UTF row " + std::to_string(r) + " out of range";
                }
            }
        }
        return {};
    }

    std::optional<uint64_t> Get(size_t row, const char* column) const {
        if (row < numbers.size()) {
            for (const auto& [name, value] : numbers[row]) {
                if (name == column) {
                    return value;
                }
            }
        }
        return std::nullopt;
    }

    std::string Text(size_t row, const char* column) const {
        if (row < texts.size()) {
            for (const auto& [name, value] : texts[row]) {
                if (name == column) {
                    return value;
                }
            }
        }
        return {};
    }
};

// The @UTF packet behind a 16-byte CPK section header: magic, a word, the little-endian packet size.
std::string ReadSection(uint64_t archive_size, const CpkRangeReader& read, uint64_t offset, const char* magic,
                        UtfTable& table) {
    Bytes head;
    if (offset > archive_size || archive_size - offset < 16 || !read(offset, 16, head) || head.size() != 16 ||
        std::memcmp(head.data(), magic, 4) != 0) {
        return std::string("no ") + std::string(magic, 4) + " section at " + std::to_string(offset);
    }
    const uint64_t size = Le64(head.data() + 8);
    if (size > kMaxCpkSection) {
        return std::string(magic, 3) + " section of " + std::to_string(size) + " bytes exceeds the limit";
    }
    if (size > archive_size - offset - 16) {
        return std::string(magic, 3) + " section truncated";
    }
    Bytes packet;
    if (!read(offset + 16, size, packet) || packet.size() != size) {
        return std::string(magic, 3) + " section unreadable";
    }
    return table.Parse(std::move(packet));
}

} // namespace

CpkInfo ReadCpkInfo(uint64_t archive_size, const CpkRangeReader& read) {
    CpkInfo info;
    UtfTable header;
    if (std::string error = ReadSection(archive_size, read, 0, "CPK ", header); !error.empty()) {
        info.error = "header: " + error;
        return info;
    }
    if (header.numbers.size() != 1) {
        info.error = "header: expected one row, found " + std::to_string(header.numbers.size());
        return info;
    }
    info.header_encrypted = header.encrypted;
    info.version = header.Get(0, "Version");
    info.revision = header.Get(0, "Revision");
    info.files = header.Get(0, "Files");
    info.align = header.Get(0, "Align");
    info.toc_offset = header.Get(0, "TocOffset");
    info.itoc_offset = header.Get(0, "ItocOffset");
    info.etoc_offset = header.Get(0, "EtocOffset");
    info.gtoc_offset = header.Get(0, "GtocOffset");
    info.content_offset = header.Get(0, "ContentOffset");
    info.tool_version = header.Text(0, "Tvers");
    if (!info.toc_offset || *info.toc_offset == 0) {
        info.error = "no TOC (file names are not stored)";
        return info;
    }
    UtfTable toc;
    if (std::string error = ReadSection(archive_size, read, *info.toc_offset, "TOC ", toc); !error.empty()) {
        info.error = "TOC: " + error;
        return info;
    }
    info.toc_encrypted = toc.encrypted;
    for (size_t r = 0; r < toc.numbers.size(); ++r) {
        CpkEntryInfo entry;
        entry.dir = toc.Text(r, "DirName");
        entry.name = toc.Text(r, "FileName");
        entry.size = toc.Get(r, "FileSize").value_or(0);
        entry.extract_size = toc.Get(r, "ExtractSize").value_or(entry.size);
        info.entries.push_back(std::move(entry));
    }
    return info;
}

} // namespace cfb
