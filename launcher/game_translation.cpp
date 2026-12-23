#include "game_translation.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <unordered_set>
#include <utility>

#include "artwork_text.h"
#include "crypto.h"
#include "net/json.h"
#include "no_clothes_models.h"
#include "rapunzel_font.h"
#include "rapunzel_font_ptbr.h"

namespace cfb {
extern const EmbeddedFile kPtBrSheetFiles[];
} // namespace cfb

namespace cfb::localization {
namespace {

constexpr uint32_t kBmdMagic = 0x12345678u;
constexpr size_t kBmdBase = 0x18;
constexpr size_t kMaxArchiveEntry = 64u << 20; // puzzle/puzzle.APK is 61 MiB
constexpr size_t kMailHeaderSize = 0x84;
constexpr size_t kMailRecordStride = 0x65D0;

template <typename T>
std::optional<T> Fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return std::nullopt;
}

uint16_t Le16(std::span<const uint8_t> d, size_t at) {
    return uint16_t(d[at]) | (uint16_t(d[at + 1]) << 8);
}

uint32_t Le32(std::span<const uint8_t> d, size_t at) {
    return uint32_t(d[at]) | (uint32_t(d[at + 1]) << 8) | (uint32_t(d[at + 2]) << 16) | (uint32_t(d[at + 3]) << 24);
}

uint32_t Be32(std::span<const uint8_t> d, size_t at) {
    return (uint32_t(d[at]) << 24) | (uint32_t(d[at + 1]) << 16) | (uint32_t(d[at + 2]) << 8) | uint32_t(d[at + 3]);
}

void PushLe16(prompts::Bytes& out, uint16_t v) {
    out.push_back(uint8_t(v & 0xFF));
    out.push_back(uint8_t((v >> 8) & 0xFF));
}

void PushLe32(prompts::Bytes& out, uint32_t v) {
    out.push_back(uint8_t(v & 0xFF));
    out.push_back(uint8_t((v >> 8) & 0xFF));
    out.push_back(uint8_t((v >> 16) & 0xFF));
    out.push_back(uint8_t((v >> 24) & 0xFF));
}

void PutLe32(prompts::Bytes& out, size_t at, uint32_t v) {
    out[at] = uint8_t(v & 0xFF);
    out[at + 1] = uint8_t((v >> 8) & 0xFF);
    out[at + 2] = uint8_t((v >> 16) & 0xFF);
    out[at + 3] = uint8_t((v >> 24) & 0xFF);
}

std::string Sha256Hex(std::string_view text) {
    uint8_t digest[32] = {};
    crypto::Sha256(reinterpret_cast<const uint8_t*>(text.data()), text.size(), digest);
    return net::hex_encode(digest, sizeof(digest));
}

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(char(cp));
    } else if (cp < 0x800) {
        out.push_back(char(0xC0 | (cp >> 6)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(char(0xE0 | (cp >> 12)));
        out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(char(0xF0 | (cp >> 18)));
        out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    }
}

bool NextUtf8(std::string_view s, size_t& i, uint32_t& cp) {
    if (i >= s.size()) return false;
    const uint8_t b0 = uint8_t(s[i]);
    if (b0 < 0x80) {
        cp = b0;
        ++i;
        return true;
    }
    if ((b0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
        const uint8_t b1 = uint8_t(s[i + 1]);
        if ((b1 & 0xC0) != 0x80) return false;
        cp = ((uint32_t(b0 & 0x1F) << 6) | uint32_t(b1 & 0x3F));
        if (cp < 0x80) return false;
        i += 2;
        return true;
    }
    if ((b0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
        const uint8_t b1 = uint8_t(s[i + 1]), b2 = uint8_t(s[i + 2]);
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
        cp = (uint32_t(b0 & 0x0F) << 12) | (uint32_t(b1 & 0x3F) << 6) | uint32_t(b2 & 0x3F);
        if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += 3;
        return true;
    }
    return false;
}

bool ParseHex4(std::string_view s, size_t at, uint16_t& out) {
    if (at + 4 > s.size()) return false;
    uint16_t v = 0;
    for (size_t k = 0; k < 4; ++k) {
        const char c = s[at + k];
        uint16_t d = 0;
        if (c >= '0' && c <= '9') d = uint16_t(c - '0');
        else if (c >= 'A' && c <= 'F') d = uint16_t(10 + c - 'A');
        else return false;
        v = uint16_t((v << 4) | d);
    }
    out = v;
    return true;
}

std::string DecodeBmdText(std::span<const uint8_t> raw) {
    std::string out;
    size_t i = 0;
    while (i + 1 < raw.size()) {
        const uint16_t u = Le16(raw, i);
        i += 2;
        if (u == 0) break;
        if (u >= 0xD800 && u <= 0xDBFF) {
            const size_t argc = (u >> 8) - 0xD8;
            char buf[64];
            int n = std::snprintf(buf, sizeof(buf), "{%04X", u);
            out.append(buf, size_t(n));
            for (size_t a = 0; a < argc && i + 1 < raw.size(); ++a) {
                const uint16_t arg = Le16(raw, i);
                i += 2;
                n = std::snprintf(buf, sizeof(buf), "%c%04X", a == 0 ? ':' : ',', arg);
                out.append(buf, size_t(n));
            }
            out.push_back('}');
        } else if (u == 0x000A) {
            out.push_back('\n');
        } else if (u == 0x007B) {
            out.append("{{");
        } else if (u == 0x007D) {
            out.append("}}");
        } else {
            AppendUtf8(out, u);
        }
    }
    return out;
}

std::optional<prompts::Bytes> EncodeBmdText(std::string_view text, std::string* error) {
    prompts::Bytes out;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '{') {
            if (i + 1 < text.size() && text[i + 1] == '{') {
                PushLe16(out, 0x007B);
                i += 2;
                continue;
            }
            uint16_t code = 0;
            if (!ParseHex4(text, i + 1, code) || code < 0xD800 || code > 0xDBFF)
                return Fail<prompts::Bytes>(error, "invalid BMD control code");
            const size_t expected = (code >> 8) - 0xD8;
            i += 5;
            PushLe16(out, code);
            if (expected > 0) {
                if (i >= text.size() || text[i] != ':') return Fail<prompts::Bytes>(error, "missing control code args");
                ++i;
                for (size_t a = 0; a < expected; ++a) {
                    if (a > 0) {
                        if (i >= text.size() || text[i] != ',') return Fail<prompts::Bytes>(error, "bad control code arg separator");
                        ++i;
                    }
                    uint16_t arg = 0;
                    if (!ParseHex4(text, i, arg)) return Fail<prompts::Bytes>(error, "bad control code arg");
                    PushLe16(out, arg);
                    i += 4;
                }
            }
            if (i >= text.size() || text[i] != '}') return Fail<prompts::Bytes>(error, "unterminated control code");
            ++i;
            continue;
        }
        if (text[i] == '}') {
            if (i + 1 < text.size() && text[i + 1] == '}') {
                PushLe16(out, 0x007D);
                i += 2;
                continue;
            }
            return Fail<prompts::Bytes>(error, "unescaped '}' in BMD text");
        }
        uint32_t cp = 0;
        if (!NextUtf8(text, i, cp) || cp > 0xFFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return Fail<prompts::Bytes>(error, "unsupported UTF-8 codepoint in BMD text");
        PushLe16(out, uint16_t(cp));
    }
    PushLe16(out, 0);
    return out;
}

std::string DecodeUtf16Le(std::span<const uint8_t> raw) {
    std::string out;
    for (size_t i = 0; i + 1 < raw.size(); i += 2) {
        const uint16_t u = Le16(raw, i);
        if (u == 0) break;
        AppendUtf8(out, u);
    }
    return out;
}

std::optional<prompts::Bytes> EncodeUtf16Le(std::string_view text, std::string* error) {
    prompts::Bytes out;
    size_t i = 0;
    while (i < text.size()) {
        uint32_t cp = 0;
        if (!NextUtf8(text, i, cp) || cp > 0xFFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return Fail<prompts::Bytes>(error, "unsupported UTF-8 codepoint for UTF-16LE");
        PushLe16(out, uint16_t(cp));
    }
    PushLe16(out, 0);
    return out;
}

prompts::Bytes EncodeBmdRelocs(const std::vector<uint32_t>& addrs) {
    prompts::Bytes out;
    uint32_t prev = 0;
    size_t i = 0;
    while (i < addrs.size()) {
        const uint32_t delta = addrs[i] - prev;
        if (i > 0 && delta == 4) {
            size_t run = 1;
            while (i + run < addrs.size() && addrs[i + run] - addrs[i + run - 1] == 4) ++run;
            if (run >= 2) {
                while (run >= 2) {
                    const size_t chunk = std::min<size_t>(run, 33);
                    out.push_back(uint8_t(((chunk - 2) << 3) | 7));
                    prev += uint32_t(chunk * 4);
                    i += chunk;
                    run -= chunk;
                }
                continue;
            }
        }
        if (delta <= 0x1FC) {
            out.push_back(uint8_t(delta >> 1));
            prev = addrs[i++];
        } else {
            const uint8_t lo = uint8_t((delta & 0xFE) | 1);
            const uint8_t hi = uint8_t((delta >> 8) & 0xFF);
            if ((lo & 7) == 7) {
                out.push_back(uint8_t(0x1FC >> 1));
                prev += 0x1FC;
            } else {
                out.push_back(lo);
                out.push_back(hi);
                prev = addrs[i++];
            }
        }
    }
    return out;
}

constexpr uint16_t kPageEnd = 0xD821;

// The lines of one page: NUL-separated, ending with the {D821} the game's reader stops at, or at `limit`.
std::vector<std::string> ScanBmdPage(std::span<const uint8_t> raw, size_t start, size_t limit) {
    std::vector<std::string> lines;
    start += start % 2; // a selection's later options point one byte into the NUL before them; the game reads the text
    size_t seg = start, cur = start;
    bool ended = false;
    while (cur + 1 < limit) {
        const uint16_t u = Le16(raw, cur);
        cur += 2;
        if (u == 0) {
            lines.push_back(DecodeBmdText(raw.subspan(seg, cur - seg)));
            seg = cur;
        } else if (u >= 0xD800 && u <= 0xDBFF) {
            cur = std::min(cur + size_t((u >> 8) - 0xD8) * 2, limit);
            if (u == kPageEnd) {
                lines.push_back(DecodeBmdText(raw.subspan(seg, cur - seg)));
                ended = true;
                break;
            }
        }
    }
    if (!ended) {
        if (seg + 1 < cur) lines.push_back(DecodeBmdText(raw.subspan(seg, cur - seg)));
        while (lines.size() > 1 && lines.back().empty()) lines.pop_back();
    }
    if (lines.empty()) lines.emplace_back();
    return lines;
}

// UTF-16 units of the text without its terminator; control codes count with their arguments.
size_t BmdUnits(std::string_view text) {
    size_t units = 0;
    for (size_t i = 0; i < text.size();) {
        const uint8_t c = uint8_t(text[i]);
        if ((c == '{' || c == '}') && i + 1 < text.size() && text[i + 1] == char(c)) {
            i += 2;
        } else if (c == '{' && i + 5 < text.size()) {
            const uint16_t code = uint16_t(std::strtoul(std::string(text.substr(i + 1, 4)).c_str(), nullptr, 16));
            units += size_t(code >> 8) - 0xD8;
            i = text.find('}', i) + 1;
        } else {
            i += c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        }
        ++units;
    }
    return units;
}

bool IsBlank(std::string_view s) {
    for (const char c : s)
        if (!std::isspace(static_cast<unsigned char>(c))) return false;
    return true;
}

// Text a player reads: more than control codes and spaces (the ideographic space included).
bool HasVisibleText(std::string_view s) {
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '{' && i + 1 < s.size() && s[i + 1] != '{') {
            const size_t close = s.find('}', i);
            if (close == std::string_view::npos) return true;
            i = close;
        } else if (c == 0xE3 && s.substr(i, 3) == "\xE3\x80\x80") {
            i += 2;
        } else if (!std::isspace(c)) {
            return true;
        }
    }
    return false;
}

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

prompts::Bytes BuildPac(const std::vector<std::pair<std::string, prompts::Bytes>>& items) {
    prompts::Bytes out;
    for (const auto& [name, payload] : items) {
        const size_t base = out.size();
        out.resize(base + 256, 0);
        const size_t nlen = std::min<size_t>(name.size(), 251);
        std::memcpy(out.data() + base, name.data(), nlen);
        PutLe32(out, base + 252, uint32_t(payload.size()));
        out.insert(out.end(), payload.begin(), payload.end());
        while (out.size() & 63) out.push_back(0);
    }
    out.resize(out.size() + 256, 0);
    return out;
}

bool NameAt(std::string_view text, size_t at, std::string_view name) {
    const size_t end = at + name.size();
    return text.substr(at, name.size()) == name && (end == text.size() || !std::isalnum(uint8_t(text[end])));
}

// A Portuguese message's PlayStation button names as the Xbox ones, as the Xbox set renames them in the English messages
// (tools/prompts/build_xbox_prompts.py): the highlighted names and two plain ones. A line naming an Xbox button already
// (another platform's message) is left as it is.
std::string XboxButtonNames(const std::string& text) {
    static constexpr std::string_view kXbox[] = {"botão A", "botão B", "botão Y", "botão LB", "botão RB"};
    static constexpr std::pair<std::string_view, std::string_view> kHighlighted[] = {
        {"botão X", "botão A"},        {"botão círculo", "botão B"}, {"botão ○", "botão B"},   {"botão quadrado", "botão X"},
        {"botão □", "botão X"},        {"botão triângulo", "botão Y"}, {"botão △", "botão Y"}, {"botão L1", "botão LB"},
        {"botão R1", "botão RB"},      {"botão OPTIONS", "botão Menu"}, {"botão START", "botão Menu"}, {"○", "B"}};
    static constexpr std::pair<std::string_view, std::string_view> kPlain[] = {{"Aperte X", "Aperte A"},
                                                                               {"pressionar START", "pressionar Menu"}};
    constexpr std::string_view kHighlight = "{D901:0004}";
    for (const std::string_view name : kXbox)
        for (size_t at = text.find(name); at != std::string::npos; at = text.find(name, at + 1))
            if (NameAt(text, at, name)) return text;
    std::string out;
    size_t at = 0;
    while (at < text.size()) {
        const size_t mark = std::min(text.find(kHighlight, at), text.size());
        std::string plain = text.substr(at, mark - at);
        for (const auto& [from, to] : kPlain)
            for (size_t p = plain.find(from); p != std::string::npos; p = plain.find(from, p + 1))
                if (NameAt(plain, p, from)) plain.replace(p, from.size(), to);
        out += plain;
        if (mark == text.size()) break;
        const size_t start = mark + kHighlight.size();
        const size_t end = std::min(text.find('{', start), text.size());
        std::string word = text.substr(start, end - start);
        const size_t lead = word.find_first_not_of(' '), trail = word.find_last_not_of(' ');
        if (lead != std::string::npos) {
            const std::string_view core = std::string_view(word).substr(lead, trail - lead + 1);
            for (const auto& [from, to] : kHighlighted)
                if (core == from) {
                    word = word.substr(0, lead) + std::string(to) + word.substr(trail + 1);
                    break;
                }
        }
        out += kHighlight;
        out += word;
        at = end;
    }
    return out;
}

} // namespace

std::span<const EmbeddedFile> EmbeddedPtBrSheets() {
    size_t count = 0;
    while (kPtBrSheetFiles[count].name != nullptr) ++count;
    return {kPtBrSheetFiles, count};
}

TranslationCatalog ParseCatalog(std::span<const EmbeddedFile> sheets) {
    TranslationCatalog catalog;
    std::unordered_set<std::string> seen;
    for (const EmbeddedFile& file : sheets) {
        const std::string_view text(reinterpret_cast<const char*>(file.data), file.size);
        const std::optional<net::Json> root = net::Json::parse(text);
        if (!root || !root->is_object()) {
            catalog.errors.push_back(std::string(file.name) + ": invalid JSON");
            continue;
        }
        const net::Json& entries = (*root)["entries"];
        if (!entries.is_array()) {
            catalog.errors.push_back(std::string(file.name) + ": missing entries array");
            continue;
        }
        for (const net::Json& item : entries.items()) {
            TranslationEntry e;
            e.id = item["id"].as_string();
            e.archive = item["archive"].as_string();
            e.entry = item["entry"].as_string();
            e.member = item["member"].as_string();
            e.slot = item["slot"].as_string();
            e.source_sha256 = item["source_sha256"].as_string();
            e.pt_br = item["pt_br"].as_string();
            if (e.id.empty() || e.archive.empty() || e.entry.empty() || e.slot.empty() || e.source_sha256.empty()) {
                catalog.errors.push_back(std::string(file.name) + ": incomplete entry");
                continue;
            }
            if (!seen.insert(e.id).second) {
                catalog.errors.push_back(std::string(file.name) + ": duplicate id " + e.id);
                continue;
            }
            if (!IsBlank(e.pt_br)) catalog.entries.push_back(std::move(e));
        }
    }
    return catalog;
}

std::optional<prompts::Bytes> ApplyBmdTranslations(
    std::span<const uint8_t> raw,
    const std::unordered_map<std::string, const TranslationEntry*>& slots,
    size_t* translated_out, size_t* fallback_out, size_t* mismatched_out, std::string* error) {
    if (raw.size() < 0x28 || Le32(raw, 0) != kBmdMagic)
        return Fail<prompts::Bytes>(error, "not a BMD file");
    const uint32_t version = Le32(raw, 4);
    const uint32_t fsize = Le32(raw, 0x0C);
    const uint32_t rel_off = Le32(raw, 0x10);
    const uint32_t count = Le32(raw, 0x1C);
    const uint32_t spk_off = Le32(raw, 0x20);
    const uint32_t spk_cnt = Le32(raw, 0x24);
    if (fsize > raw.size() || rel_off > raw.size() || 0x28 + size_t(count) * 4 > rel_off)
        return Fail<prompts::Bytes>(error, "BMD header out of range");

    size_t translated = 0, fallback = 0, mismatched = 0;

    std::vector<std::string> speakers;
    if (spk_cnt > 0) {
        const size_t spk_pos = kBmdBase + spk_off;
        if (spk_pos + size_t(spk_cnt) * 4 > rel_off) return Fail<prompts::Bytes>(error, "BMD speakers out of range");
        for (uint32_t s = 0; s < spk_cnt; ++s) {
            const size_t p = kBmdBase + Le32(raw, spk_pos + s * 4);
            if (p >= rel_off) return Fail<prompts::Bytes>(error, "BMD speaker offset out of range");
            std::string spk = DecodeUtf16Le(raw.subspan(p, rel_off - p));
            if (!IsBlank(spk)) {
                const auto it = slots.find("speaker:" + std::to_string(s));
                if (it != slots.end()) {
                    if (Sha256Hex(spk) == it->second->source_sha256) {
                        spk = it->second->pt_br;
                        ++translated;
                    } else {
                        ++mismatched;
                    }
                } else {
                    ++fallback;
                }
            }
            speakers.push_back(std::move(spk));
        }
    }

    struct Entry {
        uint32_t kind = 0;
        std::string name;
        uint16_t speaker_id = 0xFFFF;
        uint32_t unk1 = 0; // a selection's text size word
        int64_t unit_change = 0; // UTF-16 units the translations add to the entry's text
        std::vector<std::vector<std::string>> pages; // the lines of each page
        // An entry whose pages all lie in its own block is copied as it was while its text is unchanged.
        std::vector<std::vector<std::string>> original_pages;
        prompts::Bytes block;
        size_t block_pos = 0;
    };
    // Every offset something points at: a page runs to the next one, so its lines after the first stay with it.
    std::vector<size_t> starts = {rel_off, kBmdBase + size_t(spk_off)};
    for (uint32_t idx = 0; idx < count; ++idx) {
        const size_t p = kBmdBase + Le32(raw, 0x28 + idx * 4);
        if (p + 44 > rel_off) return Fail<prompts::Bytes>(error, "BMD entry out of range");
        starts.push_back(p);
        const uint32_t kind = Le32(raw, p);
        const size_t pcnt = Le16(raw, p + 36), ptrs = p + 40;
        if ((kind != 0 && kind != 1) || ptrs + pcnt * 4 + (kind == 1 ? 4 : 0) > rel_off)
            return Fail<prompts::Bytes>(error, "BMD page table out of range");
        for (size_t pi = 0; pi < pcnt; ++pi) starts.push_back(kBmdBase + Le32(raw, ptrs + pi * 4));
    }
    if (spk_cnt > 0)
        for (uint32_t s = 0; s < spk_cnt; ++s) starts.push_back(kBmdBase + Le32(raw, kBmdBase + spk_off + s * 4));
    std::sort(starts.begin(), starts.end());
    // Where an entry's block ends: the next entry, the speaker table and strings, or the relocation table.
    std::vector<size_t> bounds = {rel_off, kBmdBase + size_t(spk_off)};
    for (uint32_t idx = 0; idx < count; ++idx) bounds.push_back(kBmdBase + Le32(raw, 0x28 + idx * 4));
    for (uint32_t s = 0; s < spk_cnt; ++s) bounds.push_back(kBmdBase + Le32(raw, kBmdBase + spk_off + s * 4));
    std::sort(bounds.begin(), bounds.end());
    std::vector<Entry> entries;
    entries.reserve(count);
    for (uint32_t idx = 0; idx < count; ++idx) {
        const size_t p = kBmdBase + Le32(raw, 0x28 + idx * 4);
        if (p + 44 > rel_off) return Fail<prompts::Bytes>(error, "BMD entry out of range");
        Entry e;
        e.kind = Le32(raw, p);
        size_t nlen = 0;
        while (nlen < 32 && raw[p + 4 + nlen] != 0) ++nlen;
        e.name.assign(reinterpret_cast<const char*>(raw.data() + p + 4), nlen);
        if (e.kind > 1) return Fail<prompts::Bytes>(error, "unsupported BMD entry kind");
        const uint32_t pcnt = Le16(raw, p + 36);
        e.speaker_id = Le16(raw, p + 38);
        const size_t ptrs = p + 40;
        if (ptrs + size_t(pcnt) * 4 + (e.kind == 1 ? 4 : 0) > rel_off)
            return Fail<prompts::Bytes>(error, "BMD page table out of range");
        if (e.kind == 1) e.unk1 = Le32(raw, ptrs + size_t(pcnt) * 4); // the selection's text size word
        for (uint32_t pi = 0; pi < pcnt; ++pi) {
            const size_t po = kBmdBase + Le32(raw, ptrs + pi * 4);
            if (po >= rel_off) return Fail<prompts::Bytes>(error, "BMD page offset out of range");
            const size_t limit = std::min<size_t>(*std::upper_bound(starts.begin(), starts.end(), po), rel_off);
            std::vector<std::string> lines = ScanBmdPage(raw, po, limit);
            const std::vector<std::string> original_lines = lines;
            for (size_t li = 0; li < lines.size(); ++li) {
                std::string& line = lines[li];
                if (li == 0 ? IsBlank(line) : !HasVisibleText(line)) continue;
                std::string key = "msg:" + std::to_string(idx) + ":" + e.name + ":p" + std::to_string(pi);
                if (li > 0) key += ":l" + std::to_string(li);
                const auto it = slots.find(key);
                if (it == slots.end()) {
                    ++fallback;
                } else if (Sha256Hex(line) == it->second->source_sha256) {
                    e.unit_change += int64_t(BmdUnits(it->second->pt_br)) - int64_t(BmdUnits(line));
                    line = it->second->pt_br;
                    ++translated;
                } else {
                    ++mismatched;
                }
            }
            e.original_pages.push_back(original_lines);
            e.pages.push_back(std::move(lines));
        }
        const size_t block_end = std::min<size_t>(*std::upper_bound(bounds.begin(), bounds.end(), p), rel_off);
        bool inside = true;
        for (uint32_t pi = 0; pi < pcnt; ++pi) {
            const size_t po = kBmdBase + Le32(raw, ptrs + pi * 4);
            inside = inside && po >= ptrs + size_t(pcnt) * 4 + (e.kind == 1 ? 4 : 0) && po < block_end;
        }
        if (inside) {
            e.block.assign(raw.begin() + std::ptrdiff_t(p), raw.begin() + std::ptrdiff_t(block_end));
            e.block_pos = p;
        }
        entries.push_back(std::move(e));
    }

    if (translated_out) *translated_out += translated;
    if (fallback_out) *fallback_out += fallback;
    if (mismatched_out) *mismatched_out += mismatched;

    std::vector<uint32_t> relocs = {0x00, 0x08};
    for (uint32_t i = 0; i < count; ++i) relocs.push_back(0x10u + i * 4u);

    prompts::Bytes buf(0x28 + size_t(count) * 4, 0);
    std::vector<uint32_t> entry_offs;
    entry_offs.reserve(count);

    for (const Entry& e : entries) {
        while (buf.size() & 3) buf.push_back(0);
        entry_offs.push_back(uint32_t(buf.size() - kBmdBase));
        if (!e.block.empty() && e.pages == e.original_pages) {
            const size_t at = buf.size();
            buf.insert(buf.end(), e.block.begin(), e.block.end());
            for (size_t pi = 0; pi < e.pages.size(); ++pi) {
                PutLe32(buf, at + 40 + pi * 4, Le32(buf, at + 40 + pi * 4) + uint32_t(at - e.block_pos));
                relocs.push_back(uint32_t(at + 40 + pi * 4 - kBmdBase));
            }
            continue;
        }
        PushLe32(buf, e.kind);
        const size_t npos = buf.size();
        buf.resize(npos + 32, 0);
        std::memcpy(buf.data() + npos, e.name.data(), std::min<size_t>(e.name.size(), 32));
        PushLe16(buf, uint16_t(e.pages.size()));
        PushLe16(buf, e.speaker_id);
        const size_t ptr_pos = buf.size();
        buf.resize(ptr_pos + e.pages.size() * 4, 0);
        if (e.kind == 1) PushLe32(buf, uint32_t(int64_t(e.unk1) + 2 * e.unit_change));
        for (size_t pi = 0; pi < e.pages.size(); ++pi) {
            relocs.push_back(uint32_t(ptr_pos + pi * 4 - kBmdBase));
            PutLe32(buf, ptr_pos + pi * 4, uint32_t(buf.size() - kBmdBase));
            for (const std::string& line : e.pages[pi]) {
                const std::optional<prompts::Bytes> blob = EncodeBmdText(line, error);
                if (!blob) return std::nullopt;
                buf.insert(buf.end(), blob->begin(), blob->end());
            }
        }
        while (buf.size() & 3) buf.push_back(0);
    }

    while (buf.size() & 3) buf.push_back(0);
    const uint32_t spk_table_off = uint32_t(buf.size() - kBmdBase);
    if (!speakers.empty()) {
        const size_t ptr_pos = buf.size();
        buf.resize(ptr_pos + speakers.size() * 4, 0);
        for (size_t s = 0; s < speakers.size(); ++s) {
            const std::optional<prompts::Bytes> blob = EncodeUtf16Le(speakers[s], error);
            if (!blob) return std::nullopt;
            relocs.push_back(uint32_t(ptr_pos + s * 4 - kBmdBase));
            PutLe32(buf, ptr_pos + s * 4, uint32_t(buf.size() - kBmdBase));
            buf.insert(buf.end(), blob->begin(), blob->end());
        }
        while (buf.size() & 3) buf.push_back(0);
    }

    const uint32_t new_rel_off = uint32_t(buf.size());
    std::sort(relocs.begin(), relocs.end());
    const prompts::Bytes rel_bytes = EncodeBmdRelocs(relocs);
    buf.insert(buf.end(), rel_bytes.begin(), rel_bytes.end());

    PutLe32(buf, 0x00, kBmdMagic);
    PutLe32(buf, 0x04, version);
    PutLe32(buf, 0x08, 0);
    PutLe32(buf, 0x0C, uint32_t(buf.size()));
    PutLe32(buf, 0x10, new_rel_off);
    PutLe32(buf, 0x14, uint32_t(rel_bytes.size()));
    PutLe32(buf, 0x18, 0x10);
    PutLe32(buf, 0x1C, count);
    PutLe32(buf, 0x20, spk_table_off);
    PutLe32(buf, 0x24, uint32_t(speakers.size()));
    for (uint32_t i = 0; i < count; ++i) PutLe32(buf, 0x28 + i * 4, entry_offs[i]);
    return buf;
}

std::optional<prompts::Bytes> ApplyBfTranslations(
    std::span<const uint8_t> raw,
    const std::unordered_map<std::string, const TranslationEntry*>& slots,
    size_t* translated_out, size_t* fallback_out, size_t* mismatched_out, std::string* error) {
    if (raw.size() < 0x20 || std::memcmp(raw.data() + 8, "FLW0", 4) != 0)
        return Fail<prompts::Bytes>(error, "not a FLW0 script");
    const uint32_t sec_cnt = Le32(raw, 0x10);
    if (0x20 + size_t(sec_cnt) * 16 > raw.size()) return Fail<prompts::Bytes>(error, "FLW0 header truncated");
    struct Sec { uint32_t type, elem, count, off; };
    std::vector<Sec> secs(sec_cnt);
    int idx3 = -1;
    for (uint32_t i = 0; i < sec_cnt; ++i) {
        const size_t p = 0x20 + i * 16;
        secs[i] = {Le32(raw, p), Le32(raw, p + 4), Le32(raw, p + 8), Le32(raw, p + 12)};
        if (secs[i].type == 3 && secs[i].count > 0) idx3 = int(i);
    }
    if (idx3 < 0) return Fail<prompts::Bytes>(error, "FLW0 has no message section");
    const size_t old_off = secs[idx3].off;
    const size_t old_sz = size_t(secs[idx3].elem) * secs[idx3].count;
    if (old_off + old_sz > raw.size()) return Fail<prompts::Bytes>(error, "FLW0 message section out of range");

    const std::optional<prompts::Bytes> new_bmd =
        ApplyBmdTranslations(raw.subspan(old_off, old_sz), slots, translated_out, fallback_out, mismatched_out, error);
    if (!new_bmd) return std::nullopt;

    const int64_t delta = int64_t(new_bmd->size()) - int64_t(old_sz);
    prompts::Bytes out;
    out.reserve(size_t(int64_t(raw.size()) + delta));
    out.insert(out.end(), raw.begin(), raw.begin() + old_off);
    out.insert(out.end(), new_bmd->begin(), new_bmd->end());
    out.insert(out.end(), raw.begin() + old_off + old_sz, raw.end());

    secs[idx3].elem = 1;
    secs[idx3].count = uint32_t(new_bmd->size());
    for (uint32_t i = 0; i < sec_cnt; ++i) {
        if (int(i) != idx3 && secs[i].off > old_off) secs[i].off = uint32_t(int64_t(secs[i].off) + delta);
        const size_t p = 0x20 + i * 16;
        PutLe32(out, p, secs[i].type);
        PutLe32(out, p + 4, secs[i].elem);
        PutLe32(out, p + 8, secs[i].count);
        PutLe32(out, p + 12, secs[i].off);
    }
    // Word 4 of every BF is the offset of its last section (the file size less that section), not the file size.
    PutLe32(out, 4, uint32_t(int64_t(Le32(raw, 4)) + delta));
    return out;
}

std::optional<prompts::Bytes> ApplyEx2bTranslations(
    std::span<const uint8_t> raw,
    const std::unordered_map<std::string, const TranslationEntry*>& slots,
    size_t* translated_out, size_t* fallback_out, size_t* mismatched_out, std::string* error) {
    if (raw.size() < 0x50 || std::memcmp(raw.data(), "EX2B", 4) != 0)
        return Fail<prompts::Bytes>(error, "not an EX2B file");
    const size_t base = 0x40 + Le32(raw, 0x40);
    if (base + 20 > raw.size() || std::memcmp(raw.data() + base, "S2B\0", 4) != 0)
        return Fail<prompts::Bytes>(error, "EX2B missing S2B section");
    const uint32_t ver = Le32(raw, base + 4);
    const uint32_t cnt = Le32(raw, base + 12);
    if (base + 20 + size_t(cnt) * 4 > raw.size()) return Fail<prompts::Bytes>(error, "S2B offset table truncated");

    size_t translated = 0, fallback = 0, mismatched = 0;
    std::vector<std::string> strings;
    strings.reserve(cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        const size_t p = base + 20 + size_t(i) * 4 + Le32(raw, base + 20 + size_t(i) * 4);
        if (p >= raw.size()) return Fail<prompts::Bytes>(error, "S2B string offset out of range");
        std::string s = DecodeUtf16Le(raw.subspan(p));
        if (!IsBlank(s)) {
            const auto it = slots.find("ex2b:" + std::to_string(i));
            if (it != slots.end()) {
                if (Sha256Hex(s) == it->second->source_sha256) {
                    s = it->second->pt_br;
                    ++translated;
                } else {
                    ++mismatched;
                }
            } else {
                ++fallback;
            }
        }
        strings.push_back(std::move(s));
    }
    if (translated_out) *translated_out += translated;
    if (fallback_out) *fallback_out += fallback;
    if (mismatched_out) *mismatched_out += mismatched;

    const size_t table_len = size_t(cnt) * 4;
    prompts::Bytes pool;
    std::vector<uint32_t> offs(cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        const std::optional<prompts::Bytes> blob = EncodeUtf16Le(strings[i], error);
        if (!blob) return std::nullopt;
        offs[i] = uint32_t(table_len + pool.size() - size_t(i) * 4);
        pool.insert(pool.end(), blob->begin(), blob->end());
    }
    const uint32_t s2b_size = uint32_t(20 + table_len + pool.size());
    const size_t pad_len = (4 - (s2b_size & 3)) & 3;
    prompts::Bytes out(raw.begin(), raw.begin() + base);
    out.insert(out.end(), {'S', '2', 'B', '\0'});
    PushLe32(out, ver);
    PushLe32(out, s2b_size);
    PushLe32(out, cnt);
    PushLe32(out, 0);
    for (const uint32_t o : offs) PushLe32(out, o);
    out.insert(out.end(), pool.begin(), pool.end());
    out.resize(out.size() + pad_len, 0);
    PutLe32(out, 4, uint32_t(out.size()));
    PutLe32(out, 0x44, uint32_t(s2b_size + pad_len));
    return out;
}

std::optional<prompts::Bytes> ApplyNetworkMessageTranslations(
    std::span<const uint8_t> raw,
    const std::unordered_map<std::string, const TranslationEntry*>& slots,
    size_t* translated_out, size_t* fallback_out, size_t* mismatched_out, std::string* error) {
    if (raw.size() < 16 || Le32(raw, 0) != 1) return Fail<prompts::Bytes>(error, "not a NetworkMessage.bin file");
    const uint32_t cnt = Le32(raw, 4);
    if (16 + size_t(cnt) * 8 > raw.size()) return Fail<prompts::Bytes>(error, "NetworkMessage.bin truncated");

    size_t translated = 0, fallback = 0, mismatched = 0;
    std::vector<std::pair<uint32_t, std::string>> rows;
    rows.reserve(cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        const uint32_t mid = Le32(raw, 16 + i * 8);
        const uint32_t off = Le32(raw, 20 + i * 8);
        if (off >= raw.size()) return Fail<prompts::Bytes>(error, "NetworkMessage.bin string offset out of range");
        size_t end = off;
        while (end < raw.size() && raw[end] != 0) ++end;
        std::string text(reinterpret_cast<const char*>(raw.data() + off), end - off);
        if (!IsBlank(text)) {
            const auto it = slots.find("net:" + std::to_string(mid));
            if (it != slots.end()) {
                if (Sha256Hex(text) == it->second->source_sha256) {
                    text = it->second->pt_br;
                    ++translated;
                } else {
                    ++mismatched;
                }
            } else {
                ++fallback;
            }
        }
        rows.emplace_back(mid, std::move(text));
    }
    if (translated_out) *translated_out += translated;
    if (fallback_out) *fallback_out += fallback;
    if (mismatched_out) *mismatched_out += mismatched;

    const size_t header_len = 16 + size_t(cnt) * 8;
    prompts::Bytes out(header_len, 0);
    PutLe32(out, 0, 1);
    PutLe32(out, 4, cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        PutLe32(out, 16 + i * 8, rows[i].first);
        PutLe32(out, 20 + i * 8, uint32_t(out.size()));
        out.insert(out.end(), rows[i].second.begin(), rows[i].second.end());
        out.push_back(0);
    }
    return out;
}

std::optional<prompts::Bytes> ApplyMailDataTranslations(
    std::span<const uint8_t> raw,
    const std::unordered_map<std::string, const TranslationEntry*>& slots,
    size_t* translated_out, size_t* fallback_out, size_t* mismatched_out, std::string* error) {
    if (raw.size() < kMailHeaderSize) return Fail<prompts::Bytes>(error, "MailData.DAT too short");
    const uint32_t cnt = Be32(raw, 0);
    if (raw.size() != kMailHeaderSize + size_t(cnt) * kMailRecordStride)
        return Fail<prompts::Bytes>(error, "MailData.DAT unexpected size");

    struct MailField { std::string name; size_t off, cap; };
    static const std::vector<MailField> fields = [] {
        std::vector<MailField> f = {{"sender", 0x0028, 40}, {"subject", 0x0050, 96}, {"body", 0x00B0, 800}};
        for (int g = 0; g < 16; ++g)
            for (int s = 0; s < 8; ++s)
                f.push_back({"reply_" + std::to_string(g) + "_" + std::to_string(s),
                             size_t(0x03D0 + g * 0x620 + s * 0xC4 + 4), 192});
        return f;
    }();

    prompts::Bytes out(raw.begin(), raw.end());
    size_t translated = 0, fallback = 0, mismatched = 0;
    for (uint32_t r = 0; r < cnt; ++r) {
        const size_t rec_base = kMailHeaderSize + size_t(r) * kMailRecordStride;
        for (const MailField& mf : fields) {
            const size_t pos = rec_base + mf.off;
            const uint16_t first = Le16(raw, pos);
            if (first == 0x0000 || first == 0xFEFE) continue;
            size_t end = 0;
            while (end + 2 <= mf.cap) {
                const uint16_t u = Le16(raw, pos + end);
                if (u == 0x0000 || u == 0xFEFE) break;
                end += 2;
            }
            if (end == 0) continue;
            const std::string src = DecodeUtf16Le(raw.subspan(pos, end));
            if (IsBlank(src)) continue;
            const auto it = slots.find("mail:" + std::to_string(r) + ":" + mf.name);
            if (it == slots.end()) {
                ++fallback;
                continue;
            }
            if (Sha256Hex(src) != it->second->source_sha256) {
                ++mismatched;
                continue;
            }
            const std::optional<prompts::Bytes> enc = EncodeUtf16Le(it->second->pt_br, error);
            if (!enc) return std::nullopt;
            if (enc->size() > mf.cap)
                return Fail<prompts::Bytes>(error, "MailData.DAT slot overflow at " + it->second->id);
            std::memcpy(out.data() + pos, enc->data(), enc->size());
            for (size_t pad = enc->size(); pad + 1 < mf.cap; pad += 2) {
                out[pos + pad] = 0xFE;
                out[pos + pad + 1] = 0xFE;
            }
            ++translated;
        }
    }
    if (translated_out) *translated_out += translated;
    if (fallback_out) *fallback_out += fallback;
    if (mismatched_out) *mismatched_out += mismatched;
    return out;
}

std::optional<TranslationInstallation> BuildPtBrInstallation(
    const TranslationCatalog& catalog, const std::filesystem::path& app0,
    const prompts::Pack* xbox_pack, std::string* error, bool with_no_clothes) {
    if (!catalog.errors.empty()) return Fail<TranslationInstallation>(error, catalog.errors.front());

    // Group translations: archive -> entry -> member -> slot -> TranslationEntry*
    using SlotMap = std::unordered_map<std::string, const TranslationEntry*>;
    using MemberMap = std::map<std::string, SlotMap>;
    std::map<std::string, std::map<std::string, MemberMap>> by_archive;
    for (const TranslationEntry& e : catalog.entries) {
        by_archive[e.archive][e.entry][e.member][e.slot] = &e;
    }

    // Group English/shared Xbox prompt targets by archive -> entry.
    std::map<std::string, std::map<std::string, const prompts::Target*>> xbox_by_archive;
    if (xbox_pack) {
        for (const prompts::Target& t : xbox_pack->targets) {
            if (prompts::EntryLanguage(t.entry) == 0) {
                xbox_by_archive[t.archive][t.entry] = &t;
            }
        }
    }

    std::set<std::string> archive_names;
    for (const auto& [a, _] : by_archive) archive_names.insert(a);
    for (const auto& [a, _] : xbox_by_archive) archive_names.insert(a);
    std::map<std::string, std::set<std::string>> art_targets = artwork::Targets(artwork::PtBrPlan());
    art_targets.erase(artwork::kModelArchive);
    for (const auto& [a, _] : art_targets) archive_names.insert(a);
    if (with_no_clothes) archive_names.insert("data/Base.cpk");

    TranslationInstallation result;
    for (const std::string& archive_rel : archive_names) {
        prompts::CpkArchive cpk;
        std::string why;
        if (!cpk.Open(app0 / archive_rel, &why))
            return Fail<TranslationInstallation>(error, archive_rel + ": " + why);

        std::set<std::string> entry_names;
        if (const auto it = by_archive.find(archive_rel); it != by_archive.end())
            for (const auto& [en, _] : it->second) entry_names.insert(en);
        if (const auto it = xbox_by_archive.find(archive_rel); it != xbox_by_archive.end())
            for (const auto& [en, _] : it->second) entry_names.insert(en);
        if (const auto it = art_targets.find(archive_rel); it != art_targets.end())
            entry_names.insert(it->second.begin(), it->second.end());
        if (with_no_clothes && archive_rel == "data/Base.cpk") {
            for (const std::string& entry_name : no_clothes::BaseEntryNames()) {
                const std::string low = Lower(entry_name);
                bool present = false;
                for (const std::string& existing : entry_names) {
                    if (Lower(existing) == low) {
                        present = true;
                        break;
                    }
                }
                if (!present) entry_names.insert(entry_name);
            }
        }

        std::vector<std::pair<std::string, prompts::Bytes>> built_entries;
        std::optional<prompts::Bytes> rapunzel_sheet;
        if (archive_rel == rapunzel_font::kArchive) {
            rapunzel_sheet = rapunzel_font::BuildPtBr(cpk, &why);
            cfb_rapunzel_font_ptbr_set_ready(rapunzel_sheet.has_value());
            if (!rapunzel_sheet) std::printf("Localization: pt-BR Rapunzel text left without accents (%s)\n", why.c_str());
        }
        for (const std::string& entry_name : entry_names) {
            const prompts::CpkEntry* found = cpk.Find(entry_name);
            if (!found) return Fail<TranslationInstallation>(error, archive_rel + ": missing " + entry_name);
            std::optional<prompts::Bytes> data = cpk.Read(*found, kMaxArchiveEntry, &why);
            if (!data) return Fail<TranslationInstallation>(error, archive_rel + "/" + entry_name + ": " + why);

            const bool has_pt = by_archive.count(archive_rel) && by_archive[archive_rel].count(entry_name);
            const prompts::Target* xbox_target = nullptr;
            if (const auto ait = xbox_by_archive.find(archive_rel); ait != xbox_by_archive.end()) {
                if (const auto eit = ait->second.find(entry_name); eit != ait->second.end()) xbox_target = eit->second;
            }

            if (has_pt) {
                // The Xbox set's byte edits are the English messages'; the Portuguese ones are renamed in their text.
                std::deque<TranslationEntry> renamed;
                MemberMap renamed_members;
                const MemberMap* chosen = &by_archive[archive_rel][entry_name];
                const bool xbox_names = xbox_target && !xbox_target->bytes.empty();
                const bool base_letters = !rapunzel_sheet && archive_rel == rapunzel_font::kArchive &&
                                          entry_name == rapunzel_font::kTextEntry;
                if (xbox_names || base_letters) {
                    for (const auto& [member, slots] : *chosen)
                        for (const auto& [slot, e] : slots) {
                            renamed.push_back(*e);
                            if (xbox_names) renamed.back().pt_br = XboxButtonNames(e->pt_br);
                            if (base_letters) renamed.back().pt_br = rapunzel_font::BaseLetters(renamed.back().pt_br);
                            renamed_members[member][slot] = &renamed.back();
                        }
                    chosen = &renamed_members;
                }
                const MemberMap& members = *chosen;
                const std::string low = Lower(entry_name);
                std::optional<prompts::Bytes> patched;
                if (low.ends_with(".bmd")) {
                    patched = ApplyBmdTranslations(*data, members.at(""), &result.translated_strings,
                                                   &result.fallback_strings, &result.mismatched_strings, &why);
                } else if (low.ends_with(".bf")) {
                    patched = ApplyBfTranslations(*data, members.at(""), &result.translated_strings,
                                                  &result.fallback_strings, &result.mismatched_strings, &why);
                } else if (low.ends_with(".pac")) {
                    const std::optional<std::vector<prompts::Member>> pac_list = prompts::PacMembers(*data, &why);
                    if (!pac_list) return Fail<TranslationInstallation>(error, entry_name + ": " + why);
                    std::vector<std::pair<std::string, prompts::Bytes>> rebuilt;
                    rebuilt.reserve(pac_list->size());
                    for (const prompts::Member& m : *pac_list) {
                        const auto span = std::span<const uint8_t>(*data).subspan(m.offset, m.size);
                        const auto mit = members.find(m.name);
                        if (mit == members.end()) {
                            rebuilt.emplace_back(m.name, prompts::Bytes(span.begin(), span.end()));
                            continue;
                        }
                        const std::string mlow = Lower(m.name);
                        std::optional<prompts::Bytes> mp;
                        if (mlow.ends_with(".bmd")) {
                            mp = ApplyBmdTranslations(span, mit->second, &result.translated_strings,
                                                      &result.fallback_strings, &result.mismatched_strings, &why);
                        } else if (mlow.ends_with(".bf")) {
                            mp = ApplyBfTranslations(span, mit->second, &result.translated_strings,
                                                     &result.fallback_strings, &result.mismatched_strings, &why);
                        } else if (mlow.ends_with(".ex2b")) {
                            mp = ApplyEx2bTranslations(span, mit->second, &result.translated_strings,
                                                       &result.fallback_strings, &result.mismatched_strings, &why);
                        } else {
                            return Fail<TranslationInstallation>(error, "unsupported PAC member " + m.name);
                        }
                        if (!mp) return Fail<TranslationInstallation>(error, entry_name + "/" + m.name + ": " + why);
                        rebuilt.emplace_back(m.name, std::move(*mp));
                    }
                    patched = BuildPac(rebuilt);
                } else if (low == "network/networkmessage.bin") {
                    patched = ApplyNetworkMessageTranslations(*data, members.at(""), &result.translated_strings,
                                                              &result.fallback_strings, &result.mismatched_strings, &why);
                } else if (low.ends_with(".dat")) {
                    patched = ApplyMailDataTranslations(*data, members.at(""), &result.translated_strings,
                                                        &result.fallback_strings, &result.mismatched_strings, &why);
                } else {
                    return Fail<TranslationInstallation>(error, "unsupported pt-BR target " + entry_name);
                }
                if (!patched) return Fail<TranslationInstallation>(error, entry_name + ": " + why);
                data = std::move(*patched);
                ++result.translated_entries;
            } else if (xbox_target) {
                std::optional<prompts::Bytes> xp = prompts::ApplyTarget(*xbox_pack, *xbox_target, std::move(*data), &why);
                if (!xp) return Fail<TranslationInstallation>(error, entry_name + ": " + why);
                data = std::move(*xp);
            }
            if (archive_rel != artwork::kModelArchive) artwork::ApplyPtBr(cpk, archive_rel, entry_name, *data);
            if (with_no_clothes && archive_rel == "data/Base.cpk") {
                if (!no_clothes::ApplyBaseEntry(app0, entry_name, *data, &why))
                    return Fail<TranslationInstallation>(error, archive_rel + "/" + entry_name + ": " + why);
            }

            result.installation.bytes += data->size();
            ++result.installation.entries;
            built_entries.emplace_back(entry_name, std::move(*data));
        }

        if (rapunzel_sheet) {
            result.installation.bytes += rapunzel_sheet->size();
            ++result.installation.entries;
            built_entries.emplace_back(rapunzel_font::kEntry, std::move(*rapunzel_sheet));
        }

        std::vector<std::pair<std::string, const prompts::Bytes*>> refs;
        refs.reserve(built_entries.size());
        for (const auto& [name, bytes] : built_entries) refs.emplace_back(name, &bytes);
        std::optional<prompts::ArchiveOverlay> overlay = cpk.Overlay(refs, &why);
        if (!overlay) return Fail<TranslationInstallation>(error, archive_rel + ": " + why);
        result.installation.archives.push_back({"/app0/" + archive_rel, std::move(*overlay)});
    }
    return result;
}

} // namespace cfb::localization
