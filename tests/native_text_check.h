// What the game's own readers need from the text containers, checked on the rebuilt bytes: the message reader (page
// lines up to the {D821} that ends a page), the BMD relocation table, BF sections, PAC records, EX2B string pools and the
// NetworkMessage.bin table. Each Compare* checks a rebuilt resource against the original it replaces.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "prompt_archive.h"

namespace native_text {

using Bytes = cfb::prompts::Bytes;
using View = std::span<const uint8_t>;

constexpr size_t kBase = 0x18;
constexpr uint16_t kPageEnd = 0xD821;

inline uint16_t U16(View d, size_t at) { return uint16_t(d[at] | (d[at + 1] << 8)); }
inline uint32_t U32(View d, size_t at) {
    return uint32_t(d[at]) | (uint32_t(d[at + 1]) << 8) | (uint32_t(d[at + 2]) << 16) | (uint32_t(d[at + 3]) << 24);
}

struct PageWalk {
    size_t nuls = 0; // line breaks read before the page ends
    bool ended = false;
    size_t first_line_bytes = 0; // up to and including the first NUL
    size_t longest_line = 0;     // in UTF-16 units; the game copies a line into a fixed buffer
};

// The longest line any text of the supported game has (German ifTime.bmd).
constexpr size_t kLongestOriginalLine = 204;

// The game's reader: units until the {D821}, a NUL being a line break; it does not stop at the limit.
inline PageWalk WalkPage(View raw, size_t start, size_t limit) {
    PageWalk walk;
    start += start % 2; // an original selection points one byte into the NUL before its later options
    size_t cur = start, line_start = start, trailing = 0;
    while (cur + 1 < raw.size() && cur < limit) {
        const uint16_t u = U16(raw, cur);
        cur += 2;
        walk.longest_line = std::max(walk.longest_line, (cur - line_start) / 2);
        trailing = u == 0 ? trailing + 1 : 0;
        if (u == 0) {
            if (walk.nuls++ == 0) walk.first_line_bytes = cur - start;
            line_start = cur;
        } else if (u >= 0xD800 && u <= 0xDBFF) {
            cur += size_t((u >> 8) - 0xD8) * 2;
            if (u == kPageEnd) {
                walk.ended = true;
                break;
            }
        }
    }
    // A page without {D821} is a selection option the game reads to its NUL: the NULs after it are only alignment.
    if (!walk.ended && trailing > 1) walk.nuls -= trailing - 1;
    return walk;
}

inline std::vector<size_t> DecodeRelocs(View table) {
    std::vector<size_t> slots;
    size_t pos = 0;
    for (size_t i = 0; i < table.size();) {
        const uint8_t b = table[i++];
        if ((b & 1) == 0) {
            pos += size_t(b) << 1;
            slots.push_back(pos);
        } else if ((b & 7) == 7) {
            for (unsigned k = 0, n = ((b >> 3) & 0x1F) + 2; k < n; ++k) {
                pos += 4;
                slots.push_back(pos);
            }
        } else {
            if (i >= table.size()) return {};
            pos += size_t(b & 0xFE) | (size_t(table[i++]) << 8);
            slots.push_back(pos);
        }
    }
    return slots;
}

struct BmdModel {
    std::string error;
    size_t rel_off = 0;
    std::vector<uint32_t> kinds;
    std::vector<uint32_t> size_words; // a selection's text size word, 0 for a dialogue
    std::vector<std::string> names;
    std::vector<std::vector<size_t>> pages; // page start of each entry's pages
    std::vector<PageWalk> walks;            // the walk of every page, in order
    std::vector<size_t> slots;              // pointer slots, relative to kBase
};

// `original`: the game's own file, whose table may also relocate entries no index reaches (p02_01.bf has one).
inline BmdModel ParseBmd(View raw, bool original = false) {
    BmdModel m;
    const auto fail = [&](std::string why) {
        m.error = std::move(why);
        return m;
    };
    if (raw.size() < 0x28 || U32(raw, 0) != 0x12345678u) return fail("not a BMD");
    const uint32_t count = U32(raw, 0x1C), spk_off = U32(raw, 0x20), spk_cnt = U32(raw, 0x24);
    m.rel_off = U32(raw, 0x10);
    if (U32(raw, 0x0C) != raw.size()) return fail("file size field");
    if (U32(raw, 0x08) != 0 || U32(raw, 0x18) != 0x10) return fail("header words");
    if (m.rel_off + U32(raw, 0x14) != raw.size() || m.rel_off % 4 != 0) return fail("relocation table placement");
    if (0x28 + size_t(count) * 4 > m.rel_off) return fail("entry table");
    std::set<size_t> slots = {0x00, 0x08};
    std::vector<size_t> starts = {m.rel_off};
    for (uint32_t i = 0; i < count; ++i) {
        slots.insert(0x10 + i * 4);
        const size_t p = kBase + U32(raw, 0x28 + i * 4);
        if (p % 4 != 0 || p + 44 > m.rel_off) return fail("entry offset");
        const uint32_t kind = U32(raw, p);
        if (kind > 1) return fail("entry kind");
        const char* name = reinterpret_cast<const char*>(raw.data() + p + 4);
        for (size_t c = 0; c < 32 && name[c] != 0; ++c)
            if (name[c] < 0x20 || name[c] > 0x7E) return fail("entry name");
        const size_t pcnt = U16(raw, p + 36), ptrs = p + 40;
        if (ptrs + pcnt * 4 + (kind == 1 ? 4 : 0) > m.rel_off) return fail("page table");
        starts.push_back(p);
        m.kinds.push_back(kind);
        m.size_words.push_back(kind == 1 ? U32(raw, ptrs + pcnt * 4) : 0);
        m.names.emplace_back(name);
        m.pages.emplace_back();
        for (size_t k = 0; k < pcnt; ++k) {
            const size_t start = kBase + U32(raw, ptrs + k * 4);
            if (start >= m.rel_off) return fail("page offset"); // the original has an odd one (story_06's MSG_YESNO)
            slots.insert(ptrs + k * 4 - kBase);
            starts.push_back(start);
            m.pages.back().push_back(start);
        }
    }
    if (spk_cnt > 0) {
        if (kBase + spk_off + size_t(spk_cnt) * 4 > m.rel_off) return fail("speaker table");
        starts.push_back(kBase + spk_off);
        for (uint32_t s = 0; s < spk_cnt; ++s) {
            slots.insert(spk_off + s * 4);
            const size_t at = kBase + U32(raw, kBase + spk_off + s * 4);
            if (at % 2 != 0 || at >= m.rel_off) return fail("speaker offset");
            starts.push_back(at);
        }
    }
    std::sort(starts.begin(), starts.end());
    for (const std::vector<size_t>& entry : m.pages)
        for (const size_t start : entry)
            m.walks.push_back(WalkPage(raw, start, *std::upper_bound(starts.begin(), starts.end(), start)));
    m.slots.assign(slots.begin(), slots.end());
    const std::vector<size_t> table = DecodeRelocs(raw.subspan(m.rel_off));
    if (original) {
        const std::set<size_t> listed(table.begin(), table.end());
        for (const size_t slot : m.slots)
            if (!listed.count(slot)) return fail("relocation table misses a pointer slot");
        for (const size_t slot : table)
            if (kBase + slot + 4 > m.rel_off) return fail("relocation past the text");
    } else if (table != m.slots) {
        return fail("relocation table differs from the pointer slots");
    }
    for (const size_t slot : m.slots)
        if (U32(raw, kBase + slot) > m.rel_off) return fail("pointer past the file");
    return m;
}

// The rebuilt BMD describes the same entries and pages as the original, and every page ends as the original's did.
inline std::string CompareBmd(View original, View rebuilt, size_t* pages_checked = nullptr) {
    const BmdModel a = ParseBmd(original, true), b = ParseBmd(rebuilt);
    if (!b.error.empty()) return "rebuilt BMD: " + b.error;
    if (!a.error.empty()) return "original BMD: " + a.error;
    if (a.names != b.names || a.kinds != b.kinds) return "entries differ";
    for (size_t i = 0; i < a.pages.size(); ++i)
        if (a.pages[i].size() != b.pages[i].size()) return "page count of " + a.names[i];
    if (a.walks.size() != b.walks.size()) return "page walks";
    for (size_t i = 0; i < a.walks.size(); ++i) {
        if (a.walks[i].ended != b.walks[i].ended || a.walks[i].nuls != b.walks[i].nuls)
            return "page " + std::to_string(i) + " is not read to the same end";
    }
    for (const PageWalk& walk : b.walks)
        if (walk.longest_line > kLongestOriginalLine) return "a line longer than any the game has";
    // A selection's size word follows its text: when every option is one plain line, it changes by the bytes they gain.
    size_t page = 0;
    for (size_t i = 0; i < a.pages.size(); ++i) {
        int64_t gained = 0;
        bool plain = true;
        for (size_t k = 0; k < a.pages[i].size(); ++k, ++page) {
            plain = plain && a.walks[page].nuls == 1 && !a.walks[page].ended;
            gained += int64_t(b.walks[page].first_line_bytes) - int64_t(a.walks[page].first_line_bytes);
        }
        if (a.kinds[i] == 1 && plain && int64_t(b.size_words[i]) - int64_t(a.size_words[i]) != gained)
            return "size word of selection " + a.names[i];
    }
    if (pages_checked) *pages_checked += a.walks.size();
    return {};
}

struct BfSection {
    uint32_t type = 0, elem = 0, count = 0, off = 0;
};

inline std::vector<BfSection> BfSections(View raw) {
    std::vector<BfSection> out;
    if (raw.size() < 0x20 || std::memcmp(raw.data() + 8, "FLW0", 4) != 0) return out;
    const uint32_t n = U32(raw, 0x10);
    if (0x20 + size_t(n) * 16 > raw.size()) return {};
    for (uint32_t i = 0; i < n; ++i)
        out.push_back({U32(raw, 0x20 + i * 16), U32(raw, 0x24 + i * 16), U32(raw, 0x28 + i * 16), U32(raw, 0x2C + i * 16)});
    return out;
}

inline View BfMessages(View raw) {
    for (const BfSection& s : BfSections(raw))
        if (s.type == 3 && s.count > 0 && size_t(s.off) + size_t(s.elem) * s.count <= raw.size())
            return raw.subspan(s.off, size_t(s.elem) * s.count);
    return {};
}

inline std::string CompareBf(View original, View rebuilt, size_t* pages_checked = nullptr) {
    const std::vector<BfSection> a = BfSections(original), b = BfSections(rebuilt);
    if (a.empty() || a.size() != b.size()) return "BF sections";
    int64_t delta = 0;
    size_t text = 0;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].type == 3 && a[i].count > 0) {
            text = i;
            delta = int64_t(b[i].elem) * b[i].count - int64_t(a[i].elem) * a[i].count;
            break;
        }
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].type != b[i].type) return "BF section order";
        if (i == text) continue;
        const int64_t moved = a[i].off > a[text].off ? delta : 0;
        if (int64_t(b[i].off) != int64_t(a[i].off) + moved || a[i].elem != b[i].elem || a[i].count != b[i].count)
            return "BF section " + std::to_string(i) + " moved or resized";
        if (size_t(b[i].off) + size_t(b[i].elem) * b[i].count > rebuilt.size()) return "BF section past the file";
    }
    if (int64_t(U32(rebuilt, 4)) != int64_t(U32(original, 4)) + delta) return "BF word 4 (offset of the last section)";
    const std::string bmd = CompareBmd(BfMessages(original), BfMessages(rebuilt), pages_checked);
    return bmd.empty() ? std::string() : "BF messages: " + bmd;
}

inline std::string CompareEx2b(View original, View rebuilt) {
    for (const View v : {original, rebuilt}) {
        if (v.size() < 0x50 || std::memcmp(v.data(), "EX2B", 4) != 0) return "not an EX2B";
        if (U32(v, 4) != v.size()) return "EX2B size field";
    }
    const size_t base = 0x40 + U32(original, 0x40);
    if (U32(rebuilt, 0x40) + 0x40 != base) return "EX2B table moved";
    if (std::memcmp(original.data() + 8, rebuilt.data() + 8, 0x40 - 8) != 0 ||
        std::memcmp(original.data() + 0x48, rebuilt.data() + 0x48, base - 0x48) != 0)
        return "EX2B header or tables changed";
    if (std::memcmp(rebuilt.data() + base, "S2B\0", 4) != 0) return "no S2B";
    const uint32_t count = U32(original, base + 12), size = U32(rebuilt, base + 8);
    if (U32(rebuilt, base + 12) != count || U32(rebuilt, base + 4) != U32(original, base + 4)) return "S2B count or version";
    if (base + size > rebuilt.size() || rebuilt.size() - (base + size) >= 4) return "S2B size";
    if (U32(rebuilt, 0x44) != rebuilt.size() - base) return "EX2B section size";
    const size_t pool = base + 20 + size_t(count) * 4;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t slot = base + 20 + size_t(i) * 4, at = slot + U32(rebuilt, slot);
        if (at < pool || at % 2 != 0 || at + 2 > base + size) return "S2B string offset";
        size_t end = at;
        while (end + 2 <= base + size && U16(rebuilt, end) != 0) end += 2;
        if (end + 2 > base + size) return "S2B string not terminated";
    }
    return {};
}

inline std::string ComparePac(View original, View rebuilt, size_t* pages_checked) {
    std::string why;
    const auto a = cfb::prompts::PacMembers(original, &why), b = cfb::prompts::PacMembers(rebuilt, &why);
    if (!a || !b || a->size() != b->size()) return "PAC members";
    size_t end = 0;
    for (size_t i = 0; i < a->size(); ++i) {
        const cfb::prompts::Member &x = (*a)[i], &y = (*b)[i];
        if (x.name != y.name) return "PAC member order";
        if (y.offset % 64 != 0 || y.offset < end) return "PAC member placement";
        end = (y.offset + y.size + 63) & ~size_t(63);
        const View xo = original.subspan(x.offset, x.size), yo = rebuilt.subspan(y.offset, y.size);
        if (xo.size() == yo.size() && std::equal(xo.begin(), xo.end(), yo.begin())) continue;
        std::string r;
        std::string low = x.name;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (low.ends_with(".bmd")) r = CompareBmd(xo, yo, pages_checked);
        else if (low.ends_with(".bf")) r = CompareBf(xo, yo, pages_checked);
        else if (low.ends_with(".ex2b")) r = CompareEx2b(xo, yo);
        else if (xo.size() != yo.size() || !std::equal(xo.begin(), xo.end(), yo.begin())) r = "member changed";
        if (!r.empty()) return x.name + ": " + r;
    }
    if (rebuilt.size() < end + 256 || !std::all_of(rebuilt.begin() + std::ptrdiff_t(end), rebuilt.end(), [](uint8_t c) { return c == 0; }))
        return "PAC terminator";
    return {};
}

inline std::string CompareNetworkMessages(View original, View rebuilt) {
    for (const View v : {original, rebuilt})
        if (v.size() < 16 || U32(v, 0) != 1 || 16 + size_t(U32(v, 4)) * 8 > v.size()) return "NetworkMessage header";
    const uint32_t count = U32(original, 4);
    if (U32(rebuilt, 4) != count) return "NetworkMessage count";
    for (uint32_t i = 0; i < count; ++i) {
        if (U32(original, 16 + i * 8) != U32(rebuilt, 16 + i * 8)) return "NetworkMessage id";
        const size_t at = U32(rebuilt, 20 + i * 8);
        if (at >= rebuilt.size() || std::memchr(rebuilt.data() + at, 0, rebuilt.size() - at) == nullptr)
            return "NetworkMessage string";
    }
    return {};
}

// MailData.DAT: a big-endian record count, then fixed records whose UTF-16 fields (sender, subject, body and 16 x 8
// replies) end with a NUL and are filled with FEFE. Everything outside the fields stays as it was; an empty field stays
// empty; a text field still ends with its NUL inside its capacity and is filled the way the game's own are.
inline std::string CompareMailData(View original, View rebuilt) {
    constexpr size_t kHeader = 0x84, kStride = 0x65D0;
    if (original.size() != rebuilt.size()) return "MailData size";
    if (original.size() < kHeader) return "MailData header";
    const size_t count = size_t(original[0]) << 24 | size_t(original[1]) << 16 | size_t(original[2]) << 8 | original[3];
    if (kHeader + count * kStride != original.size()) return "MailData record count";
    struct Field { size_t off, cap; };
    std::vector<Field> fields = {{0x28, 40}, {0x50, 96}, {0xB0, 800}};
    for (size_t g = 0; g < 16; ++g)
        for (size_t s = 0; s < 8; ++s) fields.push_back({0x3D0 + g * 0x620 + s * 0xC4 + 4, 192});
    std::vector<uint8_t> in_field(original.size());
    for (size_t r = 0; r < count; ++r) {
        for (const Field& f : fields) {
            const size_t at = kHeader + r * kStride + f.off;
            std::fill(in_field.begin() + std::ptrdiff_t(at), in_field.begin() + std::ptrdiff_t(at + f.cap), 1);
            const uint16_t first = U16(original, at);
            if (first == 0 || first == 0xFEFE) {
                if (std::memcmp(original.data() + at, rebuilt.data() + at, f.cap) != 0) return "MailData empty field written";
                continue;
            }
            size_t end = 0;
            while (end < f.cap && U16(rebuilt, at + end) != 0) end += 2;
            if (end >= f.cap) return "MailData field without its NUL";
            for (size_t k = end + 2; k + 1 < f.cap; k += 2)
                if (U16(rebuilt, at + k) != 0xFEFE) return "MailData field fill";
        }
    }
    for (size_t i = 0; i < original.size(); ++i)
        if (!in_field[i] && original[i] != rebuilt[i]) return "MailData bytes outside the text fields";
    return {};
}

} // namespace native_text
