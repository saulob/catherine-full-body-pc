// The main menu's sixth label, "Exit Game" (src/exit_game.h). The title menu's lettering is one DXT5 atlas, titlemenu.dds,
// in the title scene model (field/bg/f091_001.GMD of each text language, data/Model.cpk); the plane of the sixth piano key
// already maps its empty slot. The label is composed at start from letters of the player's own menu atlases (English
// for English; Quitter le jeu, Esci dal gioco, Spiel beenden and Salir del juego from the French, Italian, German and
// Spanish ones), so no game art is stored in this program, and served through a runtime file overlay; the installed
// files are only read.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "controller_prompts.h"

namespace cfb::exit_game {

using Bytes = prompts::Bytes;

// An archive entry the label is made for: its size and CRC32 are the supported game's.
struct Entry {
    const char* path;
    char language; // EntryLanguage letter, 0 for English
    uint32_t size;
    uint32_t crc;
};
std::span<const Entry> Entries();
const Entry* EntryOfLanguage(char language);

// Pixels of the atlas.
struct Rect {
    uint32_t x, y, w, h;
};
// The sixth label's slot as the game's plane uses it (u 0 to 764, v 751 to 904 of 1024 x 4096), cut to rows that are
// free in every language and to whole 4x4 blocks.
inline constexpr Rect kSlot = {0, 752, 768, 144};

struct Label {
    Rect rect;
    Bytes rgba; // straight alpha, rect.w * rect.h pixels
};

// The label, from the English entry (checked against its size and CRC32).
std::optional<Label> ComposeLabel(std::span<const uint8_t> english_entry, std::string* error);

// The menu atlas of a title scene model, decoded to RGBA (1024 x 4096).
using Atlas = std::vector<uint8_t>;
std::optional<Atlas> DecodeMenuAtlas(std::span<const uint8_t> entry, std::string* error);

// The languages (an EntryLanguage letter, 0 for English) whose menu atlases the label of `language` is cut from.
std::span<const char> LocalizedSources(char language);

// The label in the text of `language` ("Quitter le jeu", "Esci dal gioco", "Spiel beenden", "Salir del juego"), cut from
// the letters of the menu atlases `atlas_of` returns, which the caller has checked.
using AtlasOf = std::function<const Atlas*(char language)>;
std::optional<Label> ComposeLocalizedLabel(char language, const AtlasOf& atlas_of, std::string* error);

// A mesh of the title scene model whose material's diffuse map is the menu atlas: its triangles in atlas pixels (u * 1024,
// v * 4096, so y grows down the atlas as its rows do), three corners of x, y each.
struct MenuFace {
    std::string node, material;
    std::vector<float> corners;
};
// Every such mesh of the model: the piano keys' labels, the black keys' headers and their front faces.
std::optional<std::vector<MenuFace>> MenuFaces(std::span<const uint8_t> gmd, std::string* error);

// Atlas rows are 150 pixels tall; row 5 is the sixth key's.
inline constexpr int kRowHeight = 150;
struct Box {
    int x0, y0, x1, y1; // atlas pixels, inclusive
};
// Where the label of atlas row `row` is seen whole: inside every face of that row that shows the label's left edge, and
// `margin` pixels away from those faces' edges and from every pixel another face samples. Nothing when no face shows it.
std::optional<Box> VisibleBox(std::span<const MenuFace> faces, int row, int margin);

// The Portuguese (Brazil) menu rows, from the letters of the menu atlases `atlas_of` returns, set in `entry`: each row's
// band is cleared and its label fitted into the part of the row its key shows (VisibleBox).
std::optional<Bytes> PaintPortugueseMenu(Bytes entry, const AtlasOf& atlas_of, std::string* error);

// The entry with the label set in its slot, after checking the slot is empty there.
std::optional<Bytes> PaintLabel(Bytes entry, const Label& label, std::string* error);

// The module painting Exit Game's label. The other modules of the overlay do not depend on it.
inline constexpr char kLabelModule[] = "Exit Game label";

// The archive overlay for the game in `language` (an EntryLanguage letter, 0 for English): the title scene model that
// language reads with the label (when `with_label`) and, for pt-BR, the menu, title screen and artwork. A module that
// fails is logged and left out; `applied` receives the others. With `no_clothes` and the label, the character model
// replacements from launcher/no_clothes_models.h go in the same overlay. Nothing, with `error` naming why, when nothing
// could be replaced.
std::optional<prompts::Installation> BuildInstallation(const std::filesystem::path& app0, char language,
                                                       std::string* error, bool no_clothes = false,
                                                       bool* no_clothes_installed = nullptr, bool with_label = true,
                                                       std::vector<std::string>* applied = nullptr);

} // namespace cfb::exit_game
