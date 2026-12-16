#include "controller_prompts.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <set>

#include <zlib.h>

#include "embedded_file.h"
#include "prompt_texture.h"
#include "utf8.h"

namespace cfb {

extern const EmbeddedFile kControllerPromptFiles[];

PromptStyle ParsePromptStyle(std::string_view value) {
    if (value == "xbox") return PromptStyle::kXbox;
    if (value == "playstation") return PromptStyle::kPlayStation;
    return PromptStyle::kAutomatic;
}

std::string_view PromptStyleKey(PromptStyle style) {
    switch (style) {
    case PromptStyle::kXbox: return "xbox";
    case PromptStyle::kPlayStation: return "playstation";
    default: return "auto";
    }
}

PadFamily PadFamilyOfType(int type) {
    switch (type) {
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE: return PadFamily::kXbox;
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5: return PadFamily::kPlayStation;
    default: return PadFamily::kOther;
    }
}

std::string_view PadFamilyName(PadFamily family) {
    switch (family) {
    case PadFamily::kXbox: return "Xbox";
    case PadFamily::kPlayStation: return "PlayStation";
    case PadFamily::kOther: return "generic";
    default: return "none connected";
    }
}

bool UsesXboxPrompts(PromptStyle requested, PadFamily detected) {
    if (requested != PromptStyle::kAutomatic) return requested == PromptStyle::kXbox;
    return detected != PadFamily::kPlayStation;
}

namespace prompts {
namespace {

constexpr char kPackMagic[8] = {'C', 'F', 'B', 'X', 'P', 'R', 'M', '1'};
constexpr size_t kMaxEntry = 64u << 20;
constexpr size_t kMaxImagePixels = 2048u * 2048u;
constexpr uint64_t kMaxPackPixels = 64u << 20;
constexpr uint32_t kMaxCount = 1u << 16;

constexpr char kHudArchive[] = "data/Base.cpk";
constexpr char kHudSheet[] = "vs/roomsearch.spd";
constexpr char kHudFont[] = "font/catherine.ttf";
constexpr uint32_t kHudSheetCrc = 0xd3600d9b;
constexpr uint32_t kHudFontCrc = 0x750f9121;
constexpr uint32_t kHudTexture = 1, kHudX = 57, kHudY = 14, kHudSize = 40;

bool Fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return false;
}

bool EndsWith(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() &&
           std::equal(suffix.begin(), suffix.end(), text.end() - std::ptrdiff_t(suffix.size()),
                      [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
}

class Reader {
public:
    explicit Reader(std::span<const uint8_t> bytes) : bytes_(bytes) {}
    bool ok() const { return ok_; }
    bool done() const { return pos_ == bytes_.size(); }
    uint32_t U16() { return uint32_t(Take(2, [](const uint8_t* p) { return uint64_t(p[0] | p[1] << 8); })); }
    uint32_t U32() {
        return uint32_t(Take(4, [](const uint8_t* p) {
            return uint64_t(p[0]) | uint64_t(p[1]) << 8 | uint64_t(p[2]) << 16 | uint64_t(p[3]) << 24;
        }));
    }
    std::span<const uint8_t> Span(size_t size) {
        if (!ok_ || size > bytes_.size() - pos_) {
            ok_ = false;
            return {};
        }
        pos_ += size;
        return bytes_.subspan(pos_ - size, size);
    }
    std::string String() {
        const std::span<const uint8_t> s = Span(U16());
        return std::string(s.begin(), s.end());
    }

private:
    template <typename F>
    uint64_t Take(size_t size, F read) {
        if (!ok_ || size > bytes_.size() - pos_) {
            ok_ = false;
            return 0;
        }
        pos_ += size;
        return read(bytes_.data() + pos_ - size);
    }
    std::span<const uint8_t> bytes_;
    size_t pos_ = 0;
    bool ok_ = true;
};

// The texture of a region edit as a mutable BC3 surface.
bool ApplyRegion(const Pack& pack, const RegionEdit& edit, std::span<uint8_t> data, std::string* error) {
    std::span<uint8_t> dds = data;
    if (edit.texture) {
        const auto texture = SpdTexture(data, edit.texture, error);
        if (!texture) return false;
        dds = data.subspan(texture->first, texture->second);
    }
    const std::optional<DdsInfo> info = ReadDds(dds, error);
    if (!info) return false;
    if (std::memcmp(info->fourcc, "DXT5", 4) != 0 || info->mips > 1) return Fail(error, "texture is not single-level DXT5");
    const size_t surface = size_t(info->width) * info->height;
    if (dds.size() - info->data_offset < surface) return Fail(error, "texture data truncated");
    if (edit.image >= pack.images.size()) return Fail(error, "image out of range");
    const Image& image = pack.images[edit.image];
    if (image.width != edit.w || image.height != edit.h) return Fail(error, "image size mismatch");
    if (!ReplaceBc3Region(dds.subspan(info->data_offset, surface), info->width, info->height, edit.x, edit.y, edit.w,
                          edit.h, image.rgba)) {
        return Fail(error, "region outside the texture");
    }
    return true;
}

bool ApplyBytes(const ByteEdit& edit, std::span<uint8_t> data, std::string* error) {
    if (edit.offset > data.size() || edit.before.size() > data.size() - edit.offset ||
        !std::equal(edit.before.begin(), edit.before.end(), data.begin() + edit.offset)) {
        return Fail(error, "text at " + std::to_string(edit.offset) + " differs");
    }
    std::copy(edit.after.begin(), edit.after.end(), data.begin() + edit.offset);
    return true;
}

bool ApplyEdits(const Pack& pack, const Target& target, const std::string& member, std::span<uint8_t> data,
                std::string* error) {
    for (const RegionEdit& edit : target.regions) {
        if (edit.member == member && !ApplyRegion(pack, edit, data, error)) return false;
    }
    for (const ByteEdit& edit : target.bytes) {
        if (edit.member == member && !ApplyBytes(edit, data, error)) return false;
    }
    return true;
}

} // namespace

std::optional<Pack> ParsePack(std::span<const uint8_t> bytes, std::string* error) {
    if (bytes.size() < 8 || std::memcmp(bytes.data(), kPackMagic, 8) != 0) {
        Fail(error, "not a controller prompt set");
        return std::nullopt;
    }
    Reader r(bytes.subspan(8));
    Pack pack;
    const uint32_t images = r.U32();
    uint64_t pixels = 0;
    for (uint32_t i = 0; r.ok() && i < images && i < kMaxCount; ++i) {
        Image image;
        image.width = r.U16();
        image.height = r.U16();
        const std::span<const uint8_t> packed = r.Span(r.U32());
        const size_t count = size_t(image.width) * image.height;
        pixels += count;
        if (!r.ok() || count == 0 || count > kMaxImagePixels || pixels > kMaxPackPixels) {
            Fail(error, "image " + std::to_string(i) + " out of range");
            return std::nullopt;
        }
        image.rgba.resize(count * 4);
        uLongf size = uLongf(image.rgba.size());
        if (uncompress(image.rgba.data(), &size, packed.data(), uLong(packed.size())) != Z_OK || size != image.rgba.size()) {
            Fail(error, "image " + std::to_string(i) + " corrupt");
            return std::nullopt;
        }
        pack.images.push_back(std::move(image));
    }
    const uint32_t targets = r.U32();
    for (uint32_t t = 0; r.ok() && t < targets && t < kMaxCount; ++t) {
        Target target;
        target.archive = r.String();
        target.entry = r.String();
        target.size = r.U32();
        target.crc = r.U32();
        const uint32_t regions = r.U32();
        for (uint32_t i = 0; r.ok() && i < regions && i < kMaxCount; ++i) {
            RegionEdit edit;
            edit.member = r.String();
            edit.texture = r.U32();
            edit.x = r.U16();
            edit.y = r.U16();
            edit.w = r.U16();
            edit.h = r.U16();
            edit.image = r.U32();
            if (edit.image >= pack.images.size()) r.Span(SIZE_MAX);
            target.regions.push_back(std::move(edit));
        }
        const uint32_t edits = r.U32();
        for (uint32_t i = 0; r.ok() && i < edits && i < kMaxCount; ++i) {
            ByteEdit edit;
            edit.member = r.String();
            edit.offset = r.U32();
            const uint32_t size = r.U16();
            const std::span<const uint8_t> before = r.Span(size), after = r.Span(size);
            edit.before.assign(before.begin(), before.end());
            edit.after.assign(after.begin(), after.end());
            target.bytes.push_back(std::move(edit));
        }
        if (regions >= kMaxCount || edits >= kMaxCount || target.archive.find("..") != std::string::npos ||
            target.size > kMaxEntry) {
            r.Span(SIZE_MAX);
        }
        pack.targets.push_back(std::move(target));
    }
    if (!r.ok() || !r.done() || images >= kMaxCount || targets >= kMaxCount) {
        Fail(error, "controller prompt set malformed");
        return std::nullopt;
    }
    return pack;
}

std::optional<Bytes> ApplyTarget(const Pack& pack, const Target& target, Bytes entry, std::string* error) {
    const auto fail = [&](std::string why) {
        Fail(error, target.entry + ": " + why);
        return std::optional<Bytes>();
    };
    if (entry.size() != target.size || Crc32(entry) != target.crc) return fail("not the file the prompts were made for");
    std::map<std::string, bool> members;
    for (const RegionEdit& e : target.regions) members[e.member] = true;
    for (const ByteEdit& e : target.bytes) members[e.member] = true;
    std::string why;
    for (const auto& [member, unused] : members) {
        (void)unused;
        if (member.empty()) {
            if (!ApplyEdits(pack, target, member, entry, &why)) return fail(why);
            continue;
        }
        if (EndsWith(target.entry, ".pac")) {
            const auto list = PacMembers(entry, &why);
            const Member* m = list ? FindMember(*list, member) : nullptr;
            if (!m) return fail(list ? "no " + member : why);
            if (!ApplyEdits(pack, target, member, std::span<uint8_t>(entry).subspan(m->offset, m->size), &why)) {
                return fail(member + ": " + why);
            }
        } else if (EndsWith(target.entry, ".apk")) {
            const auto list = ApkMembers(entry, &why);
            const Member* m = list ? FindMember(*list, member) : nullptr;
            if (!m) return fail(list ? "no " + member : why);
            const std::span<const uint8_t> stored = std::span<const uint8_t>(entry).subspan(m->offset, m->size);
            const bool packed = IsZzz1(stored);
            std::optional<Bytes> data = packed ? Zzz1Decompress(stored, kMaxEntry, &why) : Bytes(stored.begin(), stored.end());
            if (!data) return fail(member + ": " + why);
            if (!ApplyEdits(pack, target, member, *data, &why)) return fail(member + ": " + why);
            const Bytes rebuilt = packed ? Zzz1Compress(*data) : std::move(*data);
            std::optional<Bytes> apk = ApkReplace(entry, member, rebuilt, &why);
            if (!apk) return fail(why);
            entry = std::move(*apk);
        } else {
            return fail("members only exist in PAC and APK files");
        }
    }
    return entry;
}

char EntryLanguage(std::string_view entry) {
    const auto letter = [](char c) { return c == 'F' || c == 'G' || c == 'I' || c == 'S'; };
    size_t start = 0;
    while (start <= entry.size()) {
        const size_t end = std::min(entry.find('/', start), entry.size());
        const std::string_view part = entry.substr(start, end - start);
        const bool folder = end < entry.size();
        if (part.size() == 1 && folder && letter(part[0])) return part[0];
        if (part.size() > 2 && part[1] == '_' && letter(part[0])) return part[0];
        if (folder && part.size() > 2 && part[part.size() - 2] == '_' && letter(part.back())) return part.back();
        start = end + 1;
    }
    return 0;
}

char LanguageLetter(int system_language) {
    switch (system_language) {
    case 2: return 'F';
    case 3: return 'S';
    case 4: return 'G';
    case 5: return 'I';
    default: return 0;
    }
}

std::optional<HudPromptArtwork> LoadHudPromptArtwork(const std::filesystem::path& app0, const Pack* xbox,
                                                     std::string* error) {
    CpkArchive archive;
    if (!archive.Open(app0 / kHudArchive, error)) return std::nullopt;
    const CpkEntry* font_entry = archive.Find(kHudFont);
    if (!font_entry) {
        Fail(error, "the HUD font is missing");
        return std::nullopt;
    }
    auto font = archive.Read(*font_entry, 31468, error);
    if (!font) return std::nullopt;
    if (Crc32(*font) != kHudFontCrc) {
        Fail(error, "the HUD font differs from the supported game");
        return std::nullopt;
    }

    const CpkEntry* sheet_entry = archive.Find(kHudSheet);
    if (!sheet_entry) {
        Fail(error, "the online HUD sprite sheet is missing");
        return std::nullopt;
    }
    auto sheet = archive.Read(*sheet_entry, 1053744, error);
    if (!sheet) return std::nullopt;
    if (Crc32(*sheet) != kHudSheetCrc) {
        Fail(error, "the online HUD sprite sheet differs from the supported game");
        return std::nullopt;
    }
    if (xbox) {
        const auto target = std::find_if(xbox->targets.begin(), xbox->targets.end(), [](const Target& t) {
            return t.archive == kHudArchive && t.entry == kHudSheet && t.crc == kHudSheetCrc;
        });
        if (target == xbox->targets.end() ||
            std::none_of(target->regions.begin(), target->regions.end(), [](const RegionEdit& edit) {
                return edit.member.empty() && edit.texture == kHudTexture && edit.x == kHudX && edit.y == kHudY &&
                       edit.w == kHudSize && edit.h == kHudSize;
            })) {
            Fail(error, "the Xbox Y sprite is missing from the controller prompt set");
            return std::nullopt;
        }
        sheet = ApplyTarget(*xbox, *target, std::move(*sheet), error);
        if (!sheet) return std::nullopt;
    }
    const auto texture = SpdTexture(*sheet, kHudTexture, error);
    if (!texture) return std::nullopt;
    const auto dds = std::span(*sheet).subspan(texture->first, texture->second);
    const auto info = ReadDds(dds, error);
    if (!info) return std::nullopt;
    if (std::memcmp(info->fourcc, "DXT5", 4) == 0) {
        Bytes rgba = DecodeBc3Region(dds.subspan(info->data_offset), info->width, info->height,
                                    kHudX, kHudY, kHudSize, kHudSize);
        if (!rgba.empty()) return HudPromptArtwork{{kHudSize, kHudSize, std::move(rgba)}, std::move(*font)};
    }
    Fail(error, "the online HUD button sprite could not be decoded");
    return std::nullopt;
}

std::optional<Installation> BuildInstallation(const Pack& pack, const std::filesystem::path& app0, char language,
                                              std::string* error, const ExtraEntries* extra) {
    const auto same_entry = [](std::string_view a, std::string_view b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) {
                   return std::tolower(x) == std::tolower(y);
               });
    };
    std::map<std::string, std::vector<const Target*>> by_archive;
    for (const Target& target : pack.targets) {
        const char own = EntryLanguage(target.entry);
        if (own == 0 || own == language) by_archive[target.archive].push_back(&target);
    }
    std::set<std::string> archives;
    for (const auto& [archive_name, _] : by_archive) archives.insert(archive_name);
    if (extra) {
        for (const auto& [archive_name, _] : *extra) archives.insert(archive_name);
    }
    Installation installation;
    for (const std::string& archive_name : archives) {
        CpkArchive archive;
        std::string why;
        if (!archive.Open(app0 / PathFromUtf8(archive_name), &why)) {
            Fail(error, archive_name + ": " + why);
            return std::nullopt;
        }
        std::vector<std::string> entry_names;
        const auto add_entry = [&](const std::string& entry_name) {
            for (const std::string& existing : entry_names)
                if (same_entry(existing, entry_name)) return;
            entry_names.push_back(entry_name);
        };
        if (const auto it = by_archive.find(archive_name); it != by_archive.end()) {
            for (const Target* target : it->second) add_entry(target->entry);
        }
        if (extra) {
            if (const auto it = extra->find(archive_name); it != extra->end()) {
                for (const ExtraEntry& edit : it->second) add_entry(edit.entry);
            }
        }
        std::vector<std::pair<std::string, Bytes>> rebuilt;
        rebuilt.reserve(entry_names.size());
        for (const std::string& entry_name : entry_names) {
            const CpkEntry* entry = archive.Find(entry_name);
            if (!entry) {
                Fail(error, archive_name + ": no " + entry_name);
                return std::nullopt;
            }
            std::optional<Bytes> data = archive.Read(*entry, kMaxEntry, &why);
            if (!data) {
                Fail(error, archive_name + ": " + entry_name + ": " + why);
                return std::nullopt;
            }
            if (const auto it = by_archive.find(archive_name); it != by_archive.end()) {
                for (const Target* target : it->second) {
                    if (!same_entry(target->entry, entry_name)) continue;
                    std::optional<Bytes> changed = ApplyTarget(pack, *target, std::move(*data), &why);
                    if (!changed) {
                        Fail(error, archive_name + ": " + why);
                        return std::nullopt;
                    }
                    data = std::move(changed);
                    break;
                }
            }
            if (extra) {
                if (const auto it = extra->find(archive_name); it != extra->end()) {
                    for (const ExtraEntry& edit : it->second) {
                        if (!same_entry(edit.entry, entry_name)) continue;
                        if (!edit.transform(*data, &why)) {
                            Fail(error, archive_name + ": " + entry_name + ": " + why);
                            return std::nullopt;
                        }
                    }
                }
            }
            installation.bytes += data->size();
            ++installation.entries;
            rebuilt.emplace_back(entry->path, std::move(*data));
        }
        std::vector<std::pair<std::string, const Bytes*>> replaced;
        replaced.reserve(rebuilt.size());
        for (const auto& item : rebuilt) replaced.emplace_back(item.first, &item.second);
        std::optional<ArchiveOverlay> overlay = archive.Overlay(replaced, &why);
        if (!overlay) {
            Fail(error, archive_name + ": " + why);
            return std::nullopt;
        }
        installation.archives.push_back({"/app0/" + archive_name, std::move(*overlay)});
    }
    return installation;
}

std::span<const uint8_t> EmbeddedXboxPack() {
    for (const EmbeddedFile* file = kControllerPromptFiles; file->name; ++file) {
        if (std::string_view(file->name) == "xbox-prompts.cfbp") return {file->data, file->size};
    }
    return {};
}

} // namespace prompts

} // namespace cfb
