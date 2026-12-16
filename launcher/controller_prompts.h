// Controller prompts: the game's PlayStation button art and words, or Xbox ones served from in-memory overlays of its
// CPK archives. The Xbox set (assets/controller_prompts/xbox-prompts.cfbp, tools/prompts) holds only new art and words:
// each change names the archive entry it applies to with that entry's size and CRC32, and is rebuilt at start from the
// player's own files. Prompt style is presentation only; it never changes a binding.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "prompt_archive.h"

namespace cfb {

enum class PromptStyle { kAutomatic, kXbox, kPlayStation };
enum class PadFamily { kNone, kXbox, kPlayStation, kOther };

// A missing or unknown value is Automatic.
PromptStyle ParsePromptStyle(std::string_view value);
std::string_view PromptStyleKey(PromptStyle style);
// SDL_GamepadType to the family that picks Automatic's art.
PadFamily PadFamilyOfType(int sdl_gamepad_type);
std::string_view PadFamilyName(PadFamily family);
// Automatic shows PlayStation art for DualShock and DualSense controllers and Xbox art for everything else, no
// controller included.
bool UsesXboxPrompts(PromptStyle requested, PadFamily detected);

namespace prompts {

struct Image {
    uint32_t width = 0, height = 0;
    Bytes rgba;
};

// Pixels of a texture replaced by an image of the same size. `member` names a PAC or APK member of the entry (empty: the
// entry itself); `texture` is a sprite sheet's texture id, 0 when the data is a DDS.
struct RegionEdit {
    std::string member;
    uint32_t texture = 0;
    uint32_t x = 0, y = 0, w = 0, h = 0;
    uint32_t image = 0;
};

// Bytes of a message replaced by as many others; the bytes there must be `before`.
struct ByteEdit {
    std::string member;
    uint32_t offset = 0;
    Bytes before, after;
};

struct Target {
    std::string archive; // relative to the game folder: data/Base.cpk
    std::string entry;
    uint32_t size = 0, crc = 0;
    std::vector<RegionEdit> regions;
    std::vector<ByteEdit> bytes;
};

struct Pack {
    std::vector<Image> images;
    std::vector<Target> targets;
};

struct HudPromptArtwork {
    Image button;
    Bytes font;
};

std::optional<HudPromptArtwork> LoadHudPromptArtwork(const std::filesystem::path& app0, const Pack* xbox,
                                                     std::string* error);

std::optional<Pack> ParsePack(std::span<const uint8_t> bytes, std::string* error);
// The entry with the target's edits, after checking it is the entry they were made for.
std::optional<Bytes> ApplyTarget(const Pack& pack, const Target& target, Bytes entry, std::string* error);

struct ArchiveResult {
    std::string guest; // /app0/data/Base.cpk
    ArchiveOverlay overlay;
};

struct Installation {
    std::vector<ArchiveResult> archives;
    size_t entries = 0;
    uint64_t bytes = 0;
};

// The text language an entry belongs to: 'F', 'G', 'I' or 'S' for the French, German, Italian and Spanish copies
// (F_setting.APK, script_F/, kfsprite/F/), 0 for the files every language reads.
char EntryLanguage(std::string_view entry);
// The EntryLanguage letter of a PS4 system language; 0 for English and any other.
char LanguageLetter(int system_language);

// A CPK entry transformed after the pack's own edits, such as No Clothes rewriting an embedded character model.
struct ExtraEntry {
    std::string entry;
    std::function<bool(Bytes&, std::string*)> transform;
};
using ExtraEntries = std::map<std::string, std::vector<ExtraEntry>>;

// Every target the game reads in `language` (an EntryLanguage letter, 0 for English), or nothing with `error` naming the
// first that failed. Copies for other languages are left out: the game never opens them. Extra entries are added to their
// archives and transformed in the same overlay.
std::optional<Installation> BuildInstallation(const Pack& pack, const std::filesystem::path& app0, char language,
                                              std::string* error, const ExtraEntries* extra = nullptr);

// The embedded Xbox set; empty when the build has none.
std::span<const uint8_t> EmbeddedXboxPack();

} // namespace prompts
} // namespace cfb
