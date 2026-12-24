// Exit Game, the main menu's sixth row: the verified changes to the executable (src/exit_game.c) on a synthetic image and,
// when present, the real boot image; the label made from the player's own menu atlases, in each text language (launcher/exit_game_art.cpp) on the
// prepared game (CFB_GAME_ROOT) and on synthetic atlases; the sixth row's handler and the window's close request
// (gpu/shim/cfb_exit_request.h) as production code runs them; and how the loader, the online menu hook and the window
// use them. Everything reads: synthetic data in an isolated temporary folder, the game's files only opened for reading.
// The guest's own menu code is not run: the cursor, wrap-around, drawing and sounds are tested in the running game.
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#define _getpid getpid
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include <zlib.h>

#include "cfb_exit_request.h"
#include "cfb_launcher.h"
#include "exit_game.h"
#include "exit_game_art.h"
#include "game_patch.h"
#include "prompt_archive.h"
#include "prompt_texture.h"
#include "settings.h"
#include "title_screen_art.h"
extern "C" {
#include "runtime.h"
}
#include "utf8.h"

// The runtime file system as the game uses it, linked without the rest of the runtime.
extern "C" {
int32_t runtime_guest_errno(int host_errno) { return host_errno; }
int32_t* runtime_errno(void) {
    static int32_t value;
    return &value;
}
int runtime_online_active(void) { return 0; }
uintptr_t runtime_lookup(const RuntimeExport* table, size_t count, const char* name) {
    for (size_t i = 0; i < count; ++i) {
        if (!std::strcmp(table[i].name, name)) return reinterpret_cast<uintptr_t>(table[i].function);
    }
    return 0;
}
}

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL line %d: %s\n", line, what);
    }
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

constexpr char kBuild[] = "CUSA14836-1.00";
using Image = std::vector<uint8_t>;

std::vector<uint8_t> Hex(const char* text) {
    std::vector<uint8_t> bytes;
    std::istringstream in(text);
    for (std::string byte; in >> byte;) bytes.push_back(uint8_t(std::stoul(byte, nullptr, 16)));
    return bytes;
}

void Put(Image& image, uint64_t at, const std::vector<uint8_t>& bytes) {
    std::copy(bytes.begin(), bytes.end(), image.begin() + std::ptrdiff_t(at));
}

template <typename T>
void PutValue(Image& image, uint64_t at, T value) {
    std::memcpy(image.data() + at, &value, sizeof(value));
}

template <typename T>
T Value(const Image& image, uint64_t at) {
    T value;
    std::memcpy(&value, image.data() + at, sizeof(value));
    return value;
}

void PutCall(Image& image, uint64_t at, uint64_t target) {
    image[at] = 0xe8;
    PutValue<int32_t>(image, at + 1, int32_t(int64_t(target) - int64_t(at + 5)));
}

void PutTableLoad(Image& image, uint64_t at, uint64_t table) {
    Put(image, at, Hex("4c 8d 2d"));
    PutValue<int32_t>(image, at + 3, int32_t(int64_t(table) - int64_t(at + 7)));
}

// The sixth row's message text, as the game's menu messages hold it: UTF-16 and the end mark.
Image Utf16(const std::string& text) {
    Image out;
    for (unsigned char c : text) {
        out.push_back(c);
        out.push_back(0);
    }
    return out;
}

// A compact image with the verified code, the table, the messages and the free tail of the data segment at addresses of
// its own: the same layout as the game's at a size where hundreds of refusals run fast.
struct Fixture {
    Image image;
    CfbExitGameSites sites;
    std::vector<uint64_t> regions; // every message text region: first byte
    std::vector<std::string> originals;
};

constexpr uint64_t kSize = 0x30000;
constexpr uint32_t kTable = 0x4000, kNewTable = 0x8000, kNewTableEnd = 0x9000;
constexpr uint32_t kHandlers = 0x6000, kNames = 0x5000;
constexpr uint32_t kMessageBlock = 0x100, kMessageSize = 0x2a00;

struct RowValues {
    char name;
    int32_t message, state, animation;
    int16_t sound, move_sound;
};
constexpr RowValues kRows[5] = {{'1', 0, 101, 6, 3107, 3333},   {'2', 13, 102, 5, 3108, 3334},
                                {'3', 18, 103, 4, 3109, 3335}, {'4', 19, 26100, 3, 3110, 3336},
                                {'5', 25, 104, 2, 3111, 3337}};

Fixture MakeFixture(const std::vector<int>& original_lengths = {47, 69, 47, 58, 45}) {
    Fixture f;
    f.image.assign(kSize, 0);
    CfbExitGameSites& s = f.sites;
    s = *cfb_exit_game_sites(kBuild);
    s.table = kTable;
    s.place = 0x1100;
    s.select = 0x1000;
    s.dispatch = 0x1200;
    s.table_loads[0] = 0x2000;
    s.table_loads[1] = 0x2100;
    s.table_loads[2] = 0x2200;
    s.count_loads[0] = 0x2405;
    s.count_loads[1] = 0x2505;
    s.count_loads[2] = 0x2607;
    s.count_loads[3] = 0x2705;
    s.count_loads[4] = 0x2107;
    s.count_loads[5] = 0x2807;
    s.new_table = kNewTable;
    s.new_table_end = kNewTableEnd;
    const std::vector<uint8_t> prologue = Hex("55 48 89 e5 41 57 41 56 41 55 41 54 53");
    Put(f.image, s.select, prologue);
    Put(f.image, s.place, prologue);
    Put(f.image, s.place + 13, Hex("48 83 ec 58"));
    Put(f.image, s.dispatch, Hex("48 0f bf 83 b0 00 00 00 48 8d 04 80 49 8b 7c c5 10 48 01 df 41 ff 54 c5 08"));
    for (int i = 0; i < 5; ++i) {
        const uint64_t row = kTable + uint64_t(i) * 40;
        f.image[kNames + 2 * i] = uint8_t(kRows[i].name);
        Put(f.image, kHandlers + uint64_t(i) * 0x100, prologue);
        PutValue<uint64_t>(f.image, row, kNames + 2 * i);
        PutValue<uint64_t>(f.image, row + 8, kHandlers + uint64_t(i) * 0x100);
        PutValue<int32_t>(f.image, row + 0x18, kRows[i].message);
        PutValue<int32_t>(f.image, row + 0x1c, kRows[i].state);
        PutValue<int32_t>(f.image, row + 0x20, kRows[i].animation);
        PutValue<int16_t>(f.image, row + 0x24, kRows[i].sound);
        PutValue<int16_t>(f.image, row + 0x26, kRows[i].move_sound);
    }
    PutTableLoad(f.image, s.table_loads[0], kTable);
    PutTableLoad(f.image, s.table_loads[1], kTable);
    PutTableLoad(f.image, s.table_loads[2], kTable);
    const std::vector<uint8_t> tail = Hex("b9 05 00 00 00 48 89 df");
    for (int i : {0, 1, 3}) {
        const uint64_t at = s.count_loads[i];
        Put(f.image, at - 5, Hex("be ff ff ff ff"));
        Put(f.image, at, tail);
        Put(f.image, at + 8, Hex("4c 89 ea"));
        PutCall(f.image, at + 11, s.place);
    }
    Put(f.image, s.count_loads[2] - 7, Hex("0f bf b3 b0 00 00 00"));
    Put(f.image, s.count_loads[2], tail);
    Put(f.image, s.count_loads[2] + 8, Hex("4c 89 ea"));
    PutCall(f.image, s.count_loads[2] + 11, s.place);
    Put(f.image, s.count_loads[4], tail);
    Put(f.image, s.count_loads[4] + 8, Hex("0f bf b3 b0 00 00 00 4c 89 ea"));
    PutCall(f.image, s.count_loads[4] + 18, s.place);
    Put(f.image, s.count_loads[5] - 7, Hex("48 8b b5 e0 fe ff ff"));
    Put(f.image, s.count_loads[5], Hex("b9 05 00 00 00 45 31 c0 48 89 df 4c 89 ea"));
    PutCall(f.image, s.count_loads[5] + 14, s.select);
    Put(f.image, s.count_loads[5] + 19, Hex("85 c0 0f 84"));

    for (int language = 0; language < CFB_EXIT_GAME_LANGUAGES; ++language) {
        const uint64_t base = 0x10000 + uint64_t(language) * 0x3000;
        s.messages[language] = uint32_t(base);
        PutValue<uint32_t>(f.image, base, 0x12345678);
        PutValue<uint32_t>(f.image, base + 4, 0x10000);
        PutValue<uint32_t>(f.image, base + 0xc, kMessageSize);
        PutValue<uint32_t>(f.image, base + 0x10, kMessageSize - 44);
        PutValue<uint32_t>(f.image, base + 0x14, 0x2c);
        PutValue<uint32_t>(f.image, base + 0x18, 0x10);
        PutValue<uint32_t>(f.image, base + 0x1c, 39);
        for (uint32_t k = 0; k < 39; ++k) PutValue<uint32_t>(f.image, base + 0x28 + 4 * k, 0x100 + k * kMessageBlock);
        for (uint32_t k = 0; k < 39; ++k) {
            const uint64_t block = base + 0x100 + k * kMessageBlock + 0x18;
            std::snprintf(reinterpret_cast<char*>(&f.image[block + 4]), 12, "MSG_%02u_00", k);
            Put(f.image, block + 0x24, Hex("01 00 ff ff"));
            Put(f.image, block + 0x2c, Hex("41 d8 01 d9 01 00"));
        }
        const uint64_t block = base + 0x100 + 26 * kMessageBlock + 0x18;
        std::memcpy(&f.image[block + 4], "MSG_06_00", 10);
        const std::string text(size_t(original_lengths[size_t(language)]), char('a' + language));
        const Image units = Utf16(text);
        Put(f.image, block + 0x32, units);
        Put(f.image, block + 0x32 + units.size(), Hex("00 00 21 d8"));
        f.regions.push_back(block + 0x32);
        f.originals.push_back(text);
        s.message_crc[language] =
            cfb::prompts::Crc32(std::span<const uint8_t>(f.image).subspan(block + 0x32, units.size() + 4));
    }
    return f;
}

std::string PlanError(const Fixture& f) {
    CfbExitGamePlan plan;
    char error[256] = "";
    return cfb_exit_game_plan(f.image.data(), f.image.size(), &f.sites, &plan, error, sizeof(error)) ? std::string() : error;
}

bool Plans(const Image& image, const CfbExitGameSites& sites, CfbExitGamePlan* plan, std::string* error = nullptr) {
    char text[256] = "";
    const bool ok = cfb_exit_game_plan(image.data(), image.size(), &sites, plan, text, sizeof(text));
    if (error) *error = text;
    return ok;
}

// The five languages' texts: English, French, Italian, German, Spanish.
const std::u16string kTexts[CFB_EXIT_GAME_LANGUAGES] = {
    u"Exit the game and return to the desktop.",
    u"Quitter le jeu et retourner au bureau.",
    u"Esci dal gioco e torna al desktop.",
    u"Spiel beenden und zum Desktop zur\u00fcckkehren.",
    u"Salir del juego y volver al escritorio.",
};

Image Utf16Of(const std::u16string& text) {
    Image out;
    for (char16_t unit : text) {
        out.push_back(uint8_t(unit));
        out.push_back(uint8_t(unit >> 8));
    }
    return out;
}

int g_close_calls = 0;

// The host's close request: the first call is taken, later ones are not.
int CountingClose() {
    return ++g_close_calls == 1;
}

// ---------------------------------------------------------------------------------------------------------------------

void TestSites() {
    const CfbExitGameSites* sites = cfb_exit_game_sites(kBuild);
    CHECK(sites && std::strcmp(sites->build, kBuild) == 0);
    CHECK(!cfb_exit_game_sites("CUSA14836-1.01") && !cfb_exit_game_sites("CUSA15036-1.00") && !cfb_exit_game_sites("") &&
          !cfb_exit_game_sites(nullptr));
    CHECK(sites->table == 0x83b4d0 && sites->new_table == 0xd49800 && sites->new_table_end == 0xd4a000);
    CHECK(sites->new_table % 8 == 0 && sites->new_table + CFB_EXIT_GAME_TABLE_BYTES <= sites->new_table_end);
    CHECK(CFB_EXIT_GAME_TABLE_BYTES >= (CFB_EXIT_GAME_ROWS + 1) * CFB_EXIT_GAME_ROW_BYTES + 2);
    // The first five rows are the game's, the sixth fits after them, and the new table is past the executable's own
    // memory (the data segment ends at 0xd497f0) and inside the page it ends in.
    CHECK(sites->new_table >= 0xd497f0 && sites->new_table_end % 0x1000 == 0);
    std::set<uint32_t> distinct(std::begin(sites->count_loads), std::end(sites->count_loads));
    distinct.insert(std::begin(sites->table_loads), std::end(sites->table_loads));
    CHECK(distinct.size() == 9);
    size_t count = 0;
    const CfbLocator* locators = cfb_exit_game_locators(&count);
    CHECK(count == 3 && locators[0].count == 25 && locators[1].count == 30 && locators[2].count == 30);
    for (size_t i = 0; i < count; ++i) CHECK(locators[i].pattern[0] != CFB_ANY && locators[i].name[0]);
}

void TestPlan() {
    const Fixture f = MakeFixture();
    CfbExitGamePlan plan;
    std::string error;
    CHECK(Plans(f.image, f.sites, &plan, &error) && error.empty());
    const CfbPatchSet& set = plan.patches;
    // Three table loads, six row counts and the five descriptions in 16-byte pieces.
    size_t pieces = 0;
    for (int language = 0; language < CFB_EXIT_GAME_LANGUAGES; ++language) {
        const size_t length = size_t(f.originals[size_t(language)].size()) * 2 + 4;
        pieces += (length + CFB_PATCH_MAX_BYTES - 1) / CFB_PATCH_MAX_BYTES;
    }
    CHECK(set.count == 3 + 6 + pieces && set.count <= CFB_PATCH_SET_MAX);
    CHECK(plan.table == kNewTable && plan.table_bytes == CFB_EXIT_GAME_TABLE_BYTES);
    CHECK(cfb_patch_check(f.image.data(), f.image.size(), &set, nullptr, 0));

    // Nothing overlaps another change or the new table, and everything lies inside the image and the loader's page.
    std::set<uint64_t> written;
    for (size_t i = 0; i < set.count; ++i) {
        const CfbPatch& p = set.items[i];
        CHECK(p.length >= 1 && p.length <= CFB_PATCH_MAX_BYTES && p.offset + p.length <= f.image.size());
        CHECK(p.offset + p.length <= plan.table || p.offset >= plan.table + plan.table_bytes);
        for (uint8_t b = 0; b < p.length; ++b) CHECK(written.insert(p.offset + b).second);
    }
    uint32_t loads = 0, counts = 0;
    for (size_t i = 0; i < set.count; ++i) {
        loads += std::strcmp(set.items[i].what, "exit game table load") == 0;
        counts += std::strcmp(set.items[i].what, "exit game row count") == 0;
    }
    CHECK(loads == 3 && counts == 6);

    // Applied: the loads reach the new table, the counts are 6 and the descriptions are the Exit Game texts; every
    // other byte of the image is as the game made it.
    Image patched = f.image;
    CHECK(cfb_patch_apply(patched.data(), patched.size(), &set, nullptr, 0));
    for (uint32_t at : f.sites.table_loads) {
        CHECK(patched[at] == 0x4c && patched[at + 1] == 0x8d && patched[at + 2] == 0x2d);
        CHECK(int64_t(at) + 7 + Value<int32_t>(patched, at + 3) == int64_t(kNewTable));
    }
    for (uint32_t at : f.sites.count_loads) CHECK(patched[at] == 0xb9 && patched[at + 1] == 6 && patched[at + 2] == 0);
    for (int language = 0; language < CFB_EXIT_GAME_LANGUAGES; ++language) {
        const uint64_t first = f.regions[size_t(language)];
        const Image text = Utf16Of(kTexts[language]);
        const size_t old_length = f.originals[size_t(language)].size() * 2 + 4;
        CHECK(std::equal(text.begin(), text.end(), patched.begin() + std::ptrdiff_t(first)));
        CHECK(patched[first + text.size()] == 0 && patched[first + text.size() + 1] == 0 &&
              patched[first + text.size() + 2] == 0x21 && patched[first + text.size() + 3] == 0xd8);
        for (size_t i = text.size() + 4; i < old_length; ++i) CHECK(patched[first + i] == 0);
        CHECK(text.size() + 4 <= old_length);
        // The message after it begins as before.
        CHECK(std::equal(f.image.begin() + std::ptrdiff_t(first + old_length),
                         f.image.begin() + std::ptrdiff_t(first + old_length + 64),
                         patched.begin() + std::ptrdiff_t(first + old_length)));
    }
    size_t changed = 0;
    for (uint64_t i = 0; i < f.image.size(); ++i) changed += f.image[i] != patched[i];
    CHECK(changed > 0 && changed <= 3 * 4 + 6 * 1 + 552);
}

void TestTable() {
    Fixture f = MakeFixture();
    CfbExitGamePlan plan;
    CHECK(Plans(f.image, f.sites, &plan));
    // The loader writes the table after the relocations: the name and handler cells are addresses by then.
    Image image = f.image;
    const uint64_t base = reinterpret_cast<uint64_t>(image.data());
    for (int i = 0; i < 5; ++i) {
        const uint64_t row = kTable + uint64_t(i) * 40;
        PutValue<uint64_t>(image, row, base + Value<uint64_t>(image, row));
        PutValue<uint64_t>(image, row + 8, base + Value<uint64_t>(image, row + 8));
    }
    const Image relocated = image;
    CHECK(cfb_exit_game_write_table(image.data(), image.size(), &f.sites, 0x1122334455667788));
    for (uint64_t i = 0; i < image.size(); ++i) {
        const bool inside = i >= kNewTable && i < kNewTable + CFB_EXIT_GAME_TABLE_BYTES;
        CHECK(inside || image[i] == relocated[i]);
    }
    // The game's five rows first, byte for byte, then the sixth.
    CHECK(std::equal(relocated.begin() + kTable, relocated.begin() + kTable + 200, image.begin() + kNewTable));
    const uint64_t row = kNewTable + 5 * 40;
    CHECK(Value<uint64_t>(image, row) == base + kNewTable + 240 && image[kNewTable + 240] == '6' && image[kNewTable + 241] == 0);
    CHECK(Value<uint64_t>(image, row + 8) == 0x1122334455667788 && Value<uint64_t>(image, row + 16) == 0);
    CHECK(Value<int32_t>(image, row + 0x18) == 26 && Value<int32_t>(image, row + 0x1c) == 104 &&
          Value<int32_t>(image, row + 0x20) == 1 && Value<int16_t>(image, row + 0x24) == 3112 &&
          Value<int16_t>(image, row + 0x26) == 3338);
    // Config's row: the sixth takes the next key sound, the animation after Config's and its voice state.
    CHECK(Value<int32_t>(image, kNewTable + 4 * 40 + 0x1c) == Value<int32_t>(image, row + 0x1c));
    CHECK(Value<int32_t>(image, kNewTable + 4 * 40 + 0x20) == Value<int32_t>(image, row + 0x20) + 1);
    CHECK(Value<int16_t>(image, kNewTable + 4 * 40 + 0x24) + 1 == Value<int16_t>(image, row + 0x24));
    CHECK(Value<int16_t>(image, kNewTable + 4 * 40 + 0x26) + 1 == Value<int16_t>(image, row + 0x26));
    CHECK(Value<int32_t>(image, kNewTable + 4 * 40 + 0x18) + 1 == Value<int32_t>(image, row + 0x18));
    // Every row's handler is called with the title object plus the row's own offset: zero for all six.
    for (int i = 0; i < 6; ++i) CHECK(Value<uint64_t>(image, kNewTable + uint64_t(i) * 40 + 16) == 0);

    // Refused: the table is written once, over zeros, from the verified relocated rows.
    CHECK(!cfb_exit_game_write_table(image.data(), image.size(), &f.sites, 1));
    Image unrelocated = f.image;
    CHECK(!cfb_exit_game_write_table(unrelocated.data(), unrelocated.size(), &f.sites, 1));
    Image altered = relocated;
    altered[kTable + 0x18] = 7;
    CHECK(!cfb_exit_game_write_table(altered.data(), altered.size(), &f.sites, 1));
    CHECK(!cfb_exit_game_write_table(image.data(), 0x1000, &f.sites, 1) && !cfb_exit_game_write_table(image.data(), image.size(), nullptr, 1));
}

void TestRefusals() {
    const Fixture good = MakeFixture();
    CHECK(PlanError(good).empty());

    // Every byte of every verified instruction, row, function and message header: one changed bit refuses all of it and
    // leaves the plan empty.
    std::vector<std::pair<uint64_t, uint64_t>> ranges = {
        {good.sites.select, good.sites.select + 13}, {good.sites.place, good.sites.place + 13},
        {good.sites.dispatch, good.sites.dispatch + 25}};
    for (uint32_t at : good.sites.table_loads) ranges.emplace_back(at, at + 7);
    for (int i : {0, 1, 3}) ranges.emplace_back(good.sites.count_loads[i] - 5, good.sites.count_loads[i] + 16);
    ranges.emplace_back(good.sites.count_loads[2] - 7, good.sites.count_loads[2] + 16);
    ranges.emplace_back(good.sites.count_loads[4] - 7, good.sites.count_loads[4] + 23);
    ranges.emplace_back(good.sites.count_loads[5] - 7, good.sites.count_loads[5] + 23);
    for (int i = 0; i < 5; ++i) {
        ranges.emplace_back(kTable + uint64_t(i) * 40, kTable + uint64_t(i) * 40 + 0x28);
        ranges.emplace_back(kNames + 2 * i, kNames + 2 * i + 2);
        ranges.emplace_back(kHandlers + uint64_t(i) * 0x100, kHandlers + uint64_t(i) * 0x100 + 4);
    }
    ranges.emplace_back(kNewTable, kNewTable + CFB_EXIT_GAME_TABLE_BYTES);
    for (int language = 0; language < CFB_EXIT_GAME_LANGUAGES; ++language) {
        const uint64_t base = good.sites.messages[language];
        ranges.emplace_back(base, base + 4);
        ranges.emplace_back(base + 0x1c, base + 0x20);
        ranges.emplace_back(base + 0x28 + 4 * 26, base + 0x28 + 4 * 27);
        const uint64_t block = base + 0x100 + 26 * kMessageBlock + 0x18;
        ranges.emplace_back(block + 4, block + 13);
        ranges.emplace_back(block + 0x2c, block + 0x32);
        ranges.emplace_back(good.regions[size_t(language)],
                            good.regions[size_t(language)] + good.originals[size_t(language)].size() * 2 + 4);
    }
    size_t refused = 0, tried = 0;
    for (const auto& [from, to] : ranges) {
        for (uint64_t at = from; at < to; ++at) {
            Fixture bad = good;
            bad.image[at] ^= 0x80;
            CfbExitGamePlan plan;
            const bool ok = Plans(bad.image, bad.sites, &plan);
            ++tried;
            refused += !ok;
            CHECK(!ok && plan.patches.count == 0 && plan.table == 0);
        }
    }
    CHECK(tried > 800 && refused == tried);

    // A second copy of a locator pattern makes the code ambiguous; a missing build, a zero image and a cut image refuse.
    {
        Fixture twice = good;
        Put(twice.image, 0x3000, std::vector<uint8_t>(twice.image.begin() + 0x1200, twice.image.begin() + 0x1219));
        CHECK(!PlanError(twice).empty());
        CfbExitGamePlan plan;
        CHECK(!cfb_exit_game_plan(good.image.data(), good.image.size(), nullptr, &plan, nullptr, 0) && plan.patches.count == 0);
        const Image blank(kSize, 0);
        CHECK(!Plans(blank, good.sites, &plan) && plan.patches.count == 0);
        CHECK(!cfb_exit_game_plan(good.image.data(), 0x2000, &good.sites, &plan, nullptr, 0));
        CHECK(!cfb_exit_game_plan(good.image.data(), good.image.size() - 0x20000, &good.sites, &plan, nullptr, 0));
    }
    // The new table must stay in the loader's page, past the executable's memory and aligned.
    {
        Fixture f = good;
        CfbExitGamePlan plan;
        f.sites.new_table_end = kNewTable + CFB_EXIT_GAME_TABLE_BYTES - 8;
        CHECK(!Plans(f.image, f.sites, &plan));
        f = good;
        f.sites.new_table = kNewTable + 4;
        CHECK(!Plans(f.image, f.sites, &plan));
        f = good;
        f.sites.new_table = uint32_t(kSize) - 8;
        f.sites.new_table_end = uint32_t(kSize) + 0x1000;
        CHECK(!Plans(f.image, f.sites, &plan));
    }
    // A description longer than the message it replaces is refused whole (the longest text is 43 characters).
    {
        const Fixture shorter = MakeFixture({47, 69, 30, 58, 45});
        CHECK(PlanError(shorter).find("does not fit") != std::string::npos);
        const Fixture exact = MakeFixture({40, 38, 34, 43, 39});
        CHECK(PlanError(exact).empty());
        const Fixture one_short = MakeFixture({40, 38, 34, 42, 39});
        CHECK(PlanError(one_short).find("does not fit") != std::string::npos);
    }
    // Relocations: one writing into a change or the table keeps the feature off.
    {
        CfbExitGamePlan plan;
        CHECK(Plans(good.image, good.sites, &plan));
        const uint64_t away[] = {0x70000};
        CHECK(cfb_exit_game_check_relocations(&plan, away, 1, nullptr, 0));
        for (uint64_t target : {uint64_t(good.sites.table_loads[0]) + 3 - 4, uint64_t(good.sites.count_loads[3]),
                                uint64_t(good.regions[0]) + 4, uint64_t(kNewTable) - 4, uint64_t(kNewTable) + 100,
                                uint64_t(kNewTable) + CFB_EXIT_GAME_TABLE_BYTES - 1}) {
            char error[128] = "";
            CHECK(!cfb_exit_game_check_relocations(&plan, &target, 1, error, sizeof(error)) && error[0]);
        }
        const uint64_t edge[] = {kNewTable + CFB_EXIT_GAME_TABLE_BYTES, kNewTable - 8};
        CHECK(cfb_exit_game_check_relocations(&plan, edge, 2, nullptr, 0));
    }
}

void TestMainMenuDetection() {
    const CfbExitGameSites* sites = cfb_exit_game_sites(kBuild);
    cfb_exit_game_reset();
    CHECK(cfb_exit_game_main_menu(sites, 0x83b4d0, 5));
    CHECK(!cfb_exit_game_main_menu(sites, sites->new_table, 6) && !cfb_exit_game_active());
    cfb_exit_game_set_active(1);
    CHECK(cfb_exit_game_active());
    CHECK(cfb_exit_game_main_menu(sites, sites->new_table, 6) && cfb_exit_game_main_menu(sites, 0x83b4d0, 5));
    // Every other call of the game's menu routine is something else: the Mode, Babel and Online menus, wrong counts.
    for (uint64_t table : {0x83b5a0ull, 0x83b5f0ull, 0x83b690ull, 0x83b760ull, 0x83b800ull, 0ull}) {
        for (int count : {2, 4, 5, 6}) CHECK(!cfb_exit_game_main_menu(sites, table, count));
    }
    CHECK(!cfb_exit_game_main_menu(sites, 0x83b4d0, 6) && !cfb_exit_game_main_menu(sites, sites->new_table, 5) &&
          !cfb_exit_game_main_menu(sites, sites->new_table, 7) && !cfb_exit_game_main_menu(nullptr, 0x83b4d0, 5));
    cfb_exit_game_set_active(0);
    CHECK(!cfb_exit_game_main_menu(sites, sites->new_table, 6) && cfb_exit_game_main_menu(sites, 0x83b4d0, 5));
    cfb_exit_game_reset();
}

void TestRequest() {
    cfb_exit_game_reset();
    g_close_calls = 0;
    // The row's handler as the game calls it, through the table: it only asks the host, once.
    CHECK(!cfb_exit_game_requested());
    cfb_exit_game_set_host(CountingClose);
    int(CFB_GUEST_ABI * handler)(void*) = cfb_exit_game_title_entry;
    int title = 0;
    CHECK(handler(&title) == 0 && g_close_calls == 1 && cfb_exit_game_requested());
    // A second confirm, a repeated press or a held button never asks again, and the menu is left as it is (0).
    CHECK(handler(&title) == 0 && handler(nullptr) == 0 && g_close_calls == 1);
    CHECK(cfb_exit_game_request() == 0 && g_close_calls == 1);
    cfb_exit_game_reset();
    CHECK(!cfb_exit_game_requested());
    // The window refusing (no window, already closing) is still one request.
    g_close_calls = 1;
    cfb_exit_game_set_host(CountingClose);
    CHECK(handler(&title) == 0 && g_close_calls == 2 && cfb_exit_game_requested() && handler(&title) == 0 &&
          g_close_calls == 2);
    cfb_exit_game_reset();
    // No host registered: nothing is called, nothing fails.
    CHECK(handler(&title) == 0 && cfb_exit_game_requested());
    cfb_exit_game_reset();
}

void TestWindowRequest() {
    using namespace CfbExitRequest;
    State idle;
    CHECK(!idle.Requested() && idle.Poll(0, 0) == Step::kNone && idle.Poll(100000, 3) == Step::kNone);

    State state;
    CHECK(state.Request() && !state.Request() && !state.Request() && state.Requested());
    // Nothing mounted: the window closes at the next pass, as for the player's own close.
    CHECK(state.Poll(1000, 0) == Step::kClose && state.Poll(1002, 0) == Step::kClose);

    // Save data mounted: it waits for the writes, up to the limit, then closes anyway.
    State saving;
    CHECK(saving.Request());
    CHECK(saving.Poll(5000, 1) == Step::kWaitingForSave && saving.Poll(5002, 2) == Step::kWaitingForSave);
    CHECK(saving.Poll(5000 + kSaveWaitMs - 1, 1) == Step::kWaitingForSave);
    CHECK(saving.Poll(5000 + kSaveWaitMs, 1) == Step::kCloseSaveStillMounted);
    CHECK(saving.Poll(5000 + kSaveWaitMs + 10, 1) == Step::kCloseSaveStillMounted);
    CHECK(saving.Poll(5000 + kSaveWaitMs + 12, 0) == Step::kClose);

    State finished;
    CHECK(finished.Request() && finished.Poll(100, 1) == Step::kWaitingForSave && finished.Poll(2000, 1) == Step::kWaitingForSave);
    CHECK(finished.Poll(2002, 0) == Step::kClose);
    // The wait runs from the first pass after the request, however late the first pass is.
    State late;
    CHECK(late.Request() && late.Poll(90000, 1) == Step::kWaitingForSave && late.Poll(90000 + kSaveWaitMs, 1) == Step::kCloseSaveStillMounted);
    CHECK(kSaveWaitMs == 5000);
}

// ---------------------------------------------------------------------------------------------------------------------
// The real executable, read only.

struct Boot {
    Image image;
    std::vector<uint64_t> relative_targets, targets;
    std::vector<uint64_t> relative_values;
};

std::optional<Boot> LoadBoot(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    const auto read64 = [&]() {
        uint64_t value = 0;
        in.read(reinterpret_cast<char*>(&value), 8);
        return value;
    };
    char magic[8];
    in.read(magic, 8);
    if (std::memcmp(magic, "CFBBOOT1", 8) != 0) return std::nullopt;
    const uint64_t size = read64();
    read64();
    const uint64_t segments = read64(), relocations = read64(), imports = read64();
    read64();
    read64();
    for (int i = 0; i < 4; ++i) read64();
    const uint64_t modules = read64();
    for (uint64_t i = 0; i < modules * 7; ++i) read64();
    const uint64_t bindings = read64();
    for (uint64_t i = 0; i < bindings * 3; ++i) read64();
    for (uint64_t i = 0; i < segments * 3; ++i) read64();
    in.seekg(std::streamoff(imports * 128), std::ios::cur);
    Boot boot;
    for (uint64_t i = 0; i < relocations; ++i) {
        const uint64_t target = read64(), kind = read64(), value = read64();
        read64();
        boot.targets.push_back(target);
        if (kind == 0) {
            boot.relative_targets.push_back(target);
            boot.relative_values.push_back(value);
        }
    }
    boot.image.resize(size);
    in.read(reinterpret_cast<char*>(boot.image.data()), std::streamsize(size));
    if (!in) return std::nullopt;
    return boot;
}

void TestRealImage() {
    const fs::path file = fs::path(CFB_SOURCE_DIR) / "build" / "image" / kBuild / "boot.bin";
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) {
        std::puts("no prepared boot image: the real executable was not checked");
        return;
    }
    std::optional<Boot> boot = LoadBoot(file);
    CHECK(boot.has_value());
    if (!boot) return;
    const CfbExitGameSites* sites = cfb_exit_game_sites(kBuild);
    CfbExitGamePlan plan;
    std::string error;
    CHECK(Plans(boot->image, *sites, &plan, &error));
    if (!error.empty()) std::printf("  %s\n", error.c_str());
    // 3 loads, 6 counts and the five descriptions, each split to the patch size.
    size_t pieces = 0;
    for (const size_t bytes : {98, 142, 98, 120, 94}) pieces += (bytes + CFB_PATCH_MAX_BYTES - 1) / CFB_PATCH_MAX_BYTES;
    CHECK(plan.patches.count == 3 + 6 + pieces);
    CHECK(cfb_exit_game_check_relocations(&plan, boot->targets.data(), boot->targets.size(), nullptr, 0));
    CHECK(boot->relative_targets.size() > 10000);
    // No relocation writes into the new table, and the table's tail is all zeros in the image as built.
    CHECK(std::all_of(boot->image.begin() + sites->new_table, boot->image.begin() + sites->new_table_end,
                      [](uint8_t b) { return b == 0; }));

    // The loader's order: relocations, the table, the changes. Every changed byte is a planned one.
    Image image = boot->image;
    const uint64_t base = reinterpret_cast<uint64_t>(image.data());
    for (size_t i = 0; i < boot->relative_targets.size(); ++i) PutValue<uint64_t>(image, boot->relative_targets[i], base + boot->relative_values[i]);
    const Image relocated = image;
    CHECK(cfb_exit_game_write_table(image.data(), image.size(), sites, 0x1122334455667788));
    CHECK(cfb_patch_apply(image.data(), image.size(), &plan.patches, nullptr, 0));
    size_t differing = 0, unplanned = 0;
    std::set<uint64_t> planned;
    for (size_t i = 0; i < plan.patches.count; ++i)
        for (uint8_t b = 0; b < plan.patches.items[i].length; ++b) planned.insert(plan.patches.items[i].offset + b);
    for (uint64_t i = 0; i < image.size(); ++i) {
        if (image[i] == relocated[i]) continue;
        ++differing;
        const bool in_table = i >= sites->new_table && i < sites->new_table + CFB_EXIT_GAME_TABLE_BYTES;
        unplanned += !in_table && !planned.count(i);
    }
    CHECK(unplanned == 0 && differing > 100 && differing < 1000);
    // The real menu table is intact and its sixth row is the Exit Game row.
    CHECK(std::equal(relocated.begin() + sites->table, relocated.begin() + sites->table + 200,
                     image.begin() + sites->new_table));
    CHECK(Value<int32_t>(image, sites->new_table + 5 * 40 + 0x18) == 26);
    for (int i = 0; i < 3; ++i)
        CHECK(int64_t(sites->table_loads[i]) + 7 + Value<int32_t>(image, sites->table_loads[i] + 3) == int64_t(sites->new_table));
    for (int i = 0; i < 6; ++i) CHECK(image[sites->count_loads[i] + 1] == 6);
    // The descriptions in every language, from the real messages.
    for (int language = 0; language < CFB_EXIT_GAME_LANGUAGES; ++language) {
        const Image text = Utf16Of(kTexts[language]);
        bool found = false;
        for (size_t i = 0; i < plan.patches.count; ++i) {
            const CfbPatch& p = plan.patches.items[i];
            if (p.offset > sites->messages[language] && p.offset < sites->messages[language] + 0x2000 &&
                p.length == CFB_PATCH_MAX_BYTES &&
                std::equal(text.begin(), text.begin() + CFB_PATCH_MAX_BYTES, image.begin() + std::ptrdiff_t(p.offset))) {
                found = std::equal(text.begin(), text.end(), image.begin() + std::ptrdiff_t(p.offset));
                break;
            }
        }
        CHECK(found);
    }
    // Another executable: one byte of the menu code, the table or a message refuses it all.
    for (uint64_t at : {uint64_t(sites->select), uint64_t(sites->place) + 5, uint64_t(sites->dispatch) + 3,
                        uint64_t(sites->table_loads[2]) + 4, uint64_t(sites->count_loads[1]) + 1,
                        uint64_t(sites->count_loads[5]) + 22, uint64_t(sites->table) + 0x20 + 40,
                        uint64_t(sites->messages[3]) + 0x1c, uint64_t(sites->new_table) + 8}) {
        Image other = boot->image;
        other[at] ^= 0x10;
        CfbExitGamePlan refused;
        CHECK(!Plans(other, *sites, &refused) && refused.patches.count == 0);
    }
    std::printf("the real boot image: %zu changes planned, %zu bytes differ after the table and changes\n",
                plan.patches.count, differing);
}

// ---------------------------------------------------------------------------------------------------------------------
// The label.

constexpr uint32_t kWidth = 1024, kHeight = 4096;

// A GFS0 model whose texture table holds `textures`: name, flags, size, data, trailer, as the game's does.
Image MakeModel(const std::vector<std::pair<std::string, Image>>& textures) {
    Image out;
    const auto be32 = [&](uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8) out.push_back(uint8_t(v >> shift));
    };
    const auto be16 = [&](uint32_t v) {
        out.push_back(uint8_t(v >> 8));
        out.push_back(uint8_t(v));
    };
    out.insert(out.end(), {'G', 'F', 'S', '0'});
    be32(0x01105100);
    be32(1);
    be32(0);
    const size_t chunk = out.size();
    be32(0x01105100);
    be32(0x000100fc);
    be32(0);
    be32(0);
    be32(uint32_t(textures.size()));
    for (const auto& [name, data] : textures) {
        be16(uint32_t(name.size()));
        out.insert(out.end(), name.begin(), name.end());
        out.push_back(0);
        out.push_back(1);
        be32(uint32_t(data.size()));
        out.insert(out.end(), data.begin(), data.end());
        out.insert(out.end(), {1, 1, 0, 0});
    }
    const uint32_t length = uint32_t(out.size() - chunk);
    for (int i = 0; i < 4; ++i) out[chunk + 8 + size_t(i)] = uint8_t(length >> (24 - 8 * i));
    return out;
}

Image MakeDds(uint32_t width, uint32_t height, const char* fourcc, Image surface) {
    Image dds(128, 0);
    std::memcpy(dds.data(), "DDS ", 4);
    PutValue<uint32_t>(dds, 4, 124);
    PutValue<uint32_t>(dds, 12, height);
    PutValue<uint32_t>(dds, 16, width);
    std::memcpy(dds.data() + 84, fourcc, 4);
    dds.insert(dds.end(), surface.begin(), surface.end());
    return dds;
}

// An atlas where a rectangle of every block row holds `ink` in its first pixel; the rest transparent.
Image TransparentAtlas() {
    Image surface(size_t(kWidth) * kHeight);
    uint8_t clear[64] = {};
    uint8_t block[16];
    cfb::prompts::EncodeBc3Block(clear, block);
    for (size_t i = 0; i < surface.size(); i += 16) std::memcpy(surface.data() + i, block, 16);
    return surface;
}

// The first texture's pixels: after the table's count, its name, two flag bytes, its size and its 128-byte header.
size_t AtlasAt() {
    return 0x24 + 2 + std::strlen("titlemenu.dds") + 2 + 4 + 128;
}

void TestPaintLabel() {
    using namespace cfb::exit_game;
    CHECK(kSlot.x % 4 == 0 && kSlot.y % 4 == 0 && kSlot.w % 4 == 0 && kSlot.h % 4 == 0);
    CHECK(kSlot.y >= 749 && kSlot.y + kSlot.h <= 898 && kSlot.x + kSlot.w <= 1024 && kSlot.w >= 764);
    Label label;
    label.rect = kSlot;
    label.rgba.assign(size_t(kSlot.w) * kSlot.h * 4, 0);
    for (uint32_t y = 20; y < 100; ++y)
        for (uint32_t x = 12; x < 300; ++x) {
            uint8_t* p = &label.rgba[(size_t(y) * kSlot.w + x) * 4];
            p[0] = p[1] = p[2] = 255;
            p[3] = 255;
        }
    std::vector<std::pair<std::string, Image>> textures = {
        {"titlemenu.dds", MakeDds(kWidth, kHeight, "DXT5", TransparentAtlas())},
        {"white.dds", MakeDds(32, 32, "DXT1", Image(512, 0xff))}};
    const Image model = MakeModel(textures);
    std::string error;
    std::optional<Bytes> painted;
    {
        painted = PaintLabel(model, label, &error);
        CHECK(painted.has_value() && error.empty());
    }
    if (!painted) return;
    CHECK(painted->size() == model.size());
    // Only blocks of the slot changed; the other texture and the file around the atlas are as they were.
    const size_t atlas = AtlasAt();
    size_t differing = 0, outside = 0;
    for (size_t i = 0; i < model.size(); ++i) {
        if ((*painted)[i] == model[i]) continue;
        ++differing;
        const size_t rel = i - atlas;
        const bool inside = i >= atlas && rel < size_t(kWidth) * kHeight &&
                            rel / 16 / (kWidth / 4) >= kSlot.y / 4 && rel / 16 / (kWidth / 4) < (kSlot.y + kSlot.h) / 4 &&
                            rel / 16 % (kWidth / 4) < (kSlot.x + kSlot.w) / 4;
        outside += !inside;
    }
    CHECK(differing > 0 && outside == 0);
    uint8_t pixels[64];
    cfb::prompts::DecodeBc3Block(painted->data() + atlas + (size_t(kSlot.y / 4 + 10) * (kWidth / 4) + 5) * 16, pixels);
    CHECK(pixels[3] == 255 && pixels[0] > 240);
    cfb::prompts::DecodeBc3Block(painted->data() + atlas + (size_t(kSlot.y / 4 + 30) * (kWidth / 4) + 5) * 16, pixels);
    CHECK(pixels[3] == 0);

    // Painting the same slot twice: the slot is no longer empty.
    CHECK(!PaintLabel(*painted, label, &error).has_value() && error.find("not empty") != std::string::npos);
    // Not the game's model, texture or label shape.
    CHECK(!PaintLabel(Bytes(model.begin(), model.begin() + 20), label, &error).has_value());
    Bytes wrong_magic = model;
    wrong_magic[0] = 'X';
    CHECK(!PaintLabel(wrong_magic, label, &error).has_value() && error.find("not the title scene model") != std::string::npos);
    Bytes cut = model;
    cut.resize(atlas + 4096);
    CHECK(!PaintLabel(cut, label, &error).has_value());
    const Image small_atlas = MakeModel({{"titlemenu.dds", MakeDds(512, 512, "DXT5", Image(512 * 512))}});
    CHECK(!PaintLabel(small_atlas, label, &error).has_value() && error.find("1024 x 4096") != std::string::npos);
    const Image dxt1 = MakeModel({{"titlemenu.dds", MakeDds(kWidth, kHeight, "DXT1", Image(size_t(kWidth) * kHeight / 2))}});
    CHECK(!PaintLabel(dxt1, label, &error).has_value());
    const Image no_atlas = MakeModel({{"white.dds", MakeDds(32, 32, "DXT1", Image(512, 0xff))}});
    CHECK(!PaintLabel(no_atlas, label, &error).has_value() && error.find("no menu atlas") != std::string::npos);
    Label misaligned = label;
    misaligned.rect.y += 2;
    CHECK(!PaintLabel(model, misaligned, &error).has_value());
    Label cropped = label;
    cropped.rgba.pop_back();
    CHECK(!PaintLabel(model, cropped, &error).has_value());
    // The model the label is composed from is checked against the supported game's size and CRC32.
    CHECK(!ComposeLabel(model, &error).has_value() && error.find("not the supported game's") != std::string::npos);
    CHECK(!ComposeLabel(Bytes(), &error).has_value());
    // The entries: English and the four other languages, one size, five checksums.
    const std::span<const Entry> entries = Entries();
    CHECK(entries.size() == 5 && EntryOfLanguage(0) == &entries[0] && EntryOfLanguage('F') && EntryOfLanguage('G') &&
          EntryOfLanguage('I') && EntryOfLanguage('S') && !EntryOfLanguage('X') && !EntryOfLanguage('E'));
    std::set<uint32_t> crcs;
    for (const Entry& e : entries) {
        crcs.insert(e.crc);
        CHECK(e.size == 10436800 && std::strstr(e.path, "f091_001.GMD") && std::strncmp(e.path, "field/bg/", 9) == 0);
    }
    CHECK(crcs.size() == 5);
}

std::string FolderOf(const fs::path& p) {
    return cfb::Utf8(p);
}

void TestInstallFallbacks(const fs::path& base) {
    using namespace cfb;
    std::error_code ec;
    // No game folder, an empty one and a folder holding a Model.cpk that is not the game's: nothing is registered.
    const size_t before = runtime_file_overlay_count();
    CHECK(cfb_exit_game_art_install(nullptr, nullptr, 1) == 0 && cfb_exit_game_art_install(nullptr, "", 1) == 0);
    const fs::path empty = base / "empty_game";
    fs::create_directories(empty / "data", ec);
    CHECK(cfb_exit_game_art_install(nullptr, FolderOf(empty).c_str(), 1) == 0);
    {
        std::ofstream out(empty / "data" / "Model.cpk", std::ios::binary);
        out << "not an archive, and far too short to be one";
    }
    CHECK(cfb_exit_game_art_install(nullptr, FolderOf(empty).c_str(), 1) == 0);
    std::string error;
    CHECK(!exit_game::BuildInstallation(empty, 0, &error).has_value() && !error.empty());
    CHECK(!exit_game::BuildInstallation(empty, 'X', &error).has_value() && error.find("language") != std::string::npos);
    CHECK(runtime_file_overlay_count() == before);
}

// The label of each other text language: cut from that language's menu atlas, set inside the slot's free rows and only
// in the slot, different for every language, and refused when its letters are not where they were found.
void WriteBmp(const fs::path& path, const cfb::exit_game::Label& label) {
    const uint32_t w = label.rect.w, h = label.rect.h;
    std::vector<uint8_t> file(54 + size_t(w) * h * 3, 0);
    const auto put32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) file[at + i] = uint8_t(v >> (8 * i)); };
    file[0] = 'B';
    file[1] = 'M';
    put32(2, uint32_t(file.size()));
    put32(10, 54);
    put32(14, 40);
    put32(18, w);
    put32(22, h);
    file[26] = 1;
    file[28] = 24;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t* p = &label.rgba[(size_t(y) * w + x) * 4];
            const uint8_t background[3] = {110, 110, 140};
            uint8_t* out = &file[54 + (size_t(h - 1 - y) * w + x) * 3];
            for (int c = 0; c < 3; ++c) out[2 - c] = uint8_t((p[c] * p[3] + background[c] * (255 - p[3])) / 255);
        }
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(file.data()), std::streamsize(file.size()));
}

template <typename Read>
void TestLocalizedLabels(const Read& read, const cfb::exit_game::Label& english, std::string& error) {
    using namespace cfb;
    std::map<char, exit_game::Atlas> atlases;
    for (const exit_game::Entry& entry : exit_game::Entries()) {
        const std::optional<Image> data = read(entry);
        CHECK(data.has_value());
        if (!data) return;
        std::optional<exit_game::Atlas> atlas = exit_game::DecodeMenuAtlas(*data, &error);
        CHECK(atlas.has_value() && atlas->size() == size_t(1024) * 4096 * 4);
        if (!atlas) return;
        atlases.emplace(entry.language, std::move(*atlas));
    }
    const exit_game::AtlasOf atlas_of = [&](char language) -> const exit_game::Atlas* {
        const auto found = atlases.find(language);
        return found == atlases.end() ? nullptr : &found->second;
    };
    const char* previews = std::getenv("CFB_EXIT_GAME_PREVIEWS");
    std::set<std::vector<uint8_t>> distinct{english.rgba};
    for (const char language : {'F', 'I', 'G', 'S'}) {
        CHECK(!exit_game::LocalizedSources(language).empty());
        for (const char source : exit_game::LocalizedSources(language)) CHECK(exit_game::EntryOfLanguage(source));
        std::optional<exit_game::Label> label = exit_game::ComposeLocalizedLabel(language, atlas_of, &error);
        CHECK(label.has_value());
        if (!label) continue;
        const exit_game::Rect r = label->rect;
        CHECK(r.x == exit_game::kSlot.x && r.y == exit_game::kSlot.y && r.w == 768 && r.h == 144 &&
              label->rgba.size() == size_t(r.w) * r.h * 4);
        size_t ink = 0;
        uint32_t left = r.w, right = 0, top = r.h, bottom = 0;
        for (uint32_t y = 0; y < r.h; ++y)
            for (uint32_t x = 0; x < r.w; ++x) {
                const uint8_t* p = &label->rgba[(size_t(y) * r.w + x) * 4];
                if (p[3] <= 8) continue;
                ++ink;
                left = std::min(left, x);
                right = std::max(right, x);
                top = std::min(top, y);
                bottom = std::max(bottom, y);
                CHECK(p[0] > 200 && p[1] > 200 && p[2] > 200);
            }
        std::printf("label %c: ink %zu columns %u..%u rows %u..%u\n", language, ink, left, right, top, bottom);
        const uint32_t pinned = language == 'F' ? 0xb278ed03 : language == 'I' ? 0xb809ec5f : language == 'G' ? 0x95138c8d : 0x76c20b52;
        CHECK(prompts::Crc32(label->rgba) == pinned);
        CHECK(ink > 8000 && left >= 12 && left <= 13 && right >= 300 && right < r.w - 8 && top >= 2 && bottom < r.h - 2);
        CHECK(distinct.insert(label->rgba).second);
        // The same atlases give the same label.
        const std::optional<exit_game::Label> again = exit_game::ComposeLocalizedLabel(language, atlas_of, &error);
        CHECK(again.has_value() && again->rgba == label->rgba);
        if (previews && *previews) WriteBmp(fs::path(previews) / (std::string("label_") + language + ".bmp"), *label);

        // Painted into the language's own model: only the slot's block rows change, whichever language reads it.
        const exit_game::Entry* entry = exit_game::EntryOfLanguage(language);
        const std::optional<Image> original = read(*entry);
        CHECK(original.has_value());
        if (!original) continue;
        std::optional<Image> painted = exit_game::PaintLabel(*original, *label, &error);
        CHECK(painted.has_value());
        if (!painted) continue;
        size_t first = SIZE_MAX, last = 0;
        for (size_t i = 0; i < original->size(); ++i)
            if ((*original)[i] != (*painted)[i]) {
                first = std::min(first, i);
                last = std::max(last, i);
            }
        const size_t atlas_start = 0x39 + 128;
        CHECK(first >= atlas_start + size_t(188) * 256 * 16 && last < atlas_start + size_t(224) * 256 * 16);
    }
    if (previews && *previews) WriteBmp(fs::path(previews) / "label_E.bmp", english);

    // A missing or blank menu atlas, or a language without a label, is refused.
    CHECK(!exit_game::ComposeLocalizedLabel('F', [&](char) -> const exit_game::Atlas* { return nullptr; }, &error).has_value() &&
          error.find("missing") != std::string::npos);
    const exit_game::Atlas blank(size_t(1024) * 4096 * 4, 0);
    CHECK(!exit_game::ComposeLocalizedLabel('G', [&](char) { return &blank; }, &error).has_value() &&
          error.find("not where it was found") != std::string::npos);
    const exit_game::Atlas small(16, 0);
    CHECK(!exit_game::ComposeLocalizedLabel('S', [&](char) { return &small; }, &error).has_value());
    CHECK(!exit_game::ComposeLocalizedLabel('X', atlas_of, &error).has_value() && !exit_game::ComposeLocalizedLabel(0, atlas_of, &error).has_value());
    // Letters that moved are not found: the Italian label needs the English E too.
    std::map<char, exit_game::Atlas> without_e = atlases;
    without_e.erase(char(0));
    CHECK(!exit_game::ComposeLocalizedLabel('I', [&](char language) -> const exit_game::Atlas* {
              const auto found = without_e.find(language);
              return found == without_e.end() ? nullptr : &found->second;
          }, &error).has_value());
}
// ---------------------------------------------------------------------------------------------------------------------
// The Portuguese (Brazil) piano menu as the game draws it: which pixels of the menu atlas each key shows, read from the
// meshes of the title scene model, against the atlas the production overlay holds.

constexpr int kAtlasW = 1024, kAtlasH = 4096, kRow = 150;

// An RGB image as a PNG, for looking at the result.
void WritePng(const fs::path& path, const std::vector<uint8_t>& rgb, uint32_t w, uint32_t h) {
    std::vector<uint8_t> raw;
    raw.reserve(size_t(w * 3 + 1) * h);
    for (uint32_t y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgb.begin() + std::ptrdiff_t(size_t(y) * w * 3), rgb.begin() + std::ptrdiff_t(size_t(y + 1) * w * 3));
    }
    uLongf packed_size = compressBound(uLong(raw.size()));
    std::vector<uint8_t> packed(packed_size);
    compress2(packed.data(), &packed_size, raw.data(), uLong(raw.size()), 6);
    packed.resize(packed_size);
    std::ofstream out(path, std::ios::binary);
    const auto be32 = [&](uint32_t v) {
        const char b[4] = {char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
        out.write(b, 4);
    };
    const auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        be32(uint32_t(data.size()));
        std::vector<uint8_t> typed(type, type + 4);
        typed.insert(typed.end(), data.begin(), data.end());
        out.write(reinterpret_cast<const char*>(typed.data()), std::streamsize(typed.size()));
        be32(uint32_t(crc32(0, typed.data(), uInt(typed.size()))));
    };
    out.write("\x89PNG\r\n\x1a\n", 8);
    chunk("IHDR", {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w), uint8_t(h >> 24), uint8_t(h >> 16),
                   uint8_t(h >> 8), uint8_t(h), 8, 2, 0, 0, 0});
    chunk("IDAT", packed);
    chunk("IEND", {});
}

// For each atlas pixel, the faces (bit k for face k) whose triangles cover its centre.
using FaceBits = std::vector<uint64_t>;

FaceBits CoverFaces(const std::vector<cfb::exit_game::MenuFace>& faces) {
    FaceBits bits(size_t(kAtlasW) * kAtlasH, 0);
    for (size_t f = 0; f < faces.size(); ++f) {
        const std::vector<float>& c = faces[f].corners;
        for (size_t t = 0; t + 6 <= c.size(); t += 6) {
            const double ax = c[t], ay = c[t + 1], bx = c[t + 2], by = c[t + 3], cx = c[t + 4], cy = c[t + 5];
            const double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
            if (std::abs(area) < 1e-9) continue;
            const int x0 = std::max(0, int(std::floor(std::min({ax, bx, cx})))), x1 = std::min(kAtlasW - 1, int(std::ceil(std::max({ax, bx, cx}))));
            const int y0 = std::max(0, int(std::floor(std::min({ay, by, cy})))), y1 = std::min(kAtlasH - 1, int(std::ceil(std::max({ay, by, cy}))));
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const double px = x + 0.5, py = y + 0.5;
                    const double d0 = ((bx - ax) * (py - ay) - (by - ay) * (px - ax)) / area;
                    const double d1 = ((cx - bx) * (py - by) - (cy - by) * (px - bx)) / area;
                    const double d2 = ((ax - cx) * (py - cy) - (ay - cy) * (px - cx)) / area;
                    if (d0 >= 0 && d1 >= 0 && d2 >= 0) bits[size_t(y) * kAtlasW + x] |= uint64_t(1) << f;
                }
        }
    }
    return bits;
}

// Every pixel within `reach` pixels (both ways, both axes): the faces covering any of them, or all of them.
FaceBits Spread(const FaceBits& bits, int reach, bool all) {
    // Off the atlas no face covers anything.
    constexpr uint64_t outside = 0;
    FaceBits across(bits.size()), out(bits.size());
    for (int y = 0; y < kAtlasH; ++y)
        for (int x = 0; x < kAtlasW; ++x) {
            uint64_t v = all ? ~uint64_t(0) : 0;
            for (int k = -reach; k <= reach; ++k) {
                const int nx = x + k;
                const uint64_t b = nx < 0 || nx >= kAtlasW ? outside : bits[size_t(y) * kAtlasW + nx];
                v = all ? v & b : v | b;
            }
            across[size_t(y) * kAtlasW + x] = v;
        }
    for (int y = 0; y < kAtlasH; ++y)
        for (int x = 0; x < kAtlasW; ++x) {
            uint64_t v = all ? ~uint64_t(0) : 0;
            for (int k = -reach; k <= reach; ++k) {
                const int ny = y + k;
                const uint64_t b = ny < 0 || ny >= kAtlasH ? outside : across[size_t(ny) * kAtlasW + x];
                v = all ? v & b : v | b;
            }
            out[size_t(y) * kAtlasW + x] = v;
        }
    return out;
}

bool Inked(const cfb::exit_game::Atlas& atlas, int x, int y) {
    return atlas[(size_t(y) * kAtlasW + x) * 4 + 3] > 8;
}

// The ink of one band of the atlas against what the keys show: `own` the faces showing the band's label.
struct BandFit {
    size_t ink = 0, clipped = 0, foreign = 0;
    int left = kAtlasW, right = -1, top = kAtlasH, bottom = -1;
};

BandFit CheckBand(const cfb::exit_game::Atlas& atlas, int band, uint64_t own, const FaceBits& inside, const FaceBits& near,
                  std::vector<uint8_t>* marks) {
    BandFit fit;
    for (int y = band * kRow; y < std::min(band * kRow + kRow, kAtlasH); ++y)
        for (int x = 0; x < kAtlasW; ++x) {
            if (!Inked(atlas, x, y)) continue;
            const size_t i = size_t(y) * kAtlasW + x;
            ++fit.ink;
            fit.left = std::min(fit.left, x);
            fit.right = std::max(fit.right, x);
            fit.top = std::min(fit.top, y);
            fit.bottom = std::max(fit.bottom, y);
            // Clipped: some pixel within two of it is off a face that shows the label. Foreign: a face that shows
            // another label (or none) samples a pixel within two of it.
            const bool clipped = own && (inside[i] & own) != own, foreign = (near[i] & ~own) != 0;
            fit.clipped += clipped;
            fit.foreign += foreign;
            if (marks && (clipped || foreign)) (*marks)[i] = 1;
        }
    return fit;
}

void TestPortugueseMenu(const fs::path& app0, const Image& english_gmd) {
    namespace eg = cfb::exit_game;
    std::string error;
    const std::optional<std::vector<eg::MenuFace>> parsed = eg::MenuFaces(english_gmd, &error);
    CHECK(parsed.has_value());
    if (!parsed) {
        std::printf("  title scene meshes: %s\n", error.c_str());
        return;
    }
    const std::vector<eg::MenuFace>& faces = *parsed;
    // The six main menu keys, the sub-menus' keys (one row shared by two keys), and the two black keys' headers with
    // their front faces, twice each.
    std::set<std::string> materials;
    for (const eg::MenuFace& face : faces) materials.insert(face.material);
    CHECK(faces.size() == 33 && materials.size() == 26);
    if (faces.size() > 64) return;
    CHECK(!eg::MenuFaces(Image(english_gmd.begin(), english_gmd.begin() + 0x9e0000), &error).has_value());
    CHECK(!eg::MenuFaces(Image(english_gmd.begin(), english_gmd.begin() + 0x8a6770), &error).has_value());

    // Both overlays from the production code: the English one (with the Exit Game label) and the Portuguese one.
    const auto built_atlas = [&](char language) -> std::optional<eg::Atlas> {
        std::optional<cfb::prompts::Installation> installation = eg::BuildInstallation(app0, language, &error);
        if (!installation) return std::nullopt;
        for (const cfb::prompts::FilePatch& patch : installation->archives.front().overlay.patches) {
            if (patch.label != eg::Entries().front().path) continue;
            // The atlas has one level: the game samples nothing but these pixels.
            const std::string_view data(reinterpret_cast<const char*>(patch.data.data()), patch.data.size());
            const size_t name = data.find("titlemenu.dds");
            const std::optional<cfb::prompts::DdsInfo> dds =
                name == std::string_view::npos ? std::nullopt
                                               : cfb::prompts::ReadDds(std::span<const uint8_t>(patch.data).subspan(name + 13 + 6), &error);
            CHECK(dds && dds->mips <= 1 && dds->width == 1024 && dds->height == 4096);
            return eg::DecodeMenuAtlas(patch.data, &error);
        }
        return std::nullopt;
    };
    const std::optional<eg::Atlas> english = built_atlas(0), portuguese = built_atlas('P');
    CHECK(english.has_value() && portuguese.has_value());
    if (!english || !portuguese) return;

    const FaceBits covered = CoverFaces(faces), inside = Spread(covered, 2, true), near = Spread(covered, 2, false);
    // A face belongs to the band of its middle; it shows the band's label when the English label lies on it.
    const int bands = (kAtlasH + kRow - 1) / kRow;
    std::vector<uint64_t> own(size_t(bands), 0);
    std::vector<int> face_band(faces.size());
    for (size_t f = 0; f < faces.size(); ++f) {
        float top = 1e9f, bottom = -1e9f;
        for (size_t k = 1; k < faces[f].corners.size(); k += 2) {
            top = std::min(top, faces[f].corners[k]);
            bottom = std::max(bottom, faces[f].corners[k]);
        }
        face_band[f] = int((top + bottom) / 2) / kRow;
        CHECK(top > -8 && bottom < kAtlasH + 8 && face_band[f] >= 0 && face_band[f] < 27);
        size_t ink = 0, on = 0, anywhere = 0;
        for (int y = 0; y < kAtlasH; ++y)
            for (int x = 0; x < kAtlasW; ++x) {
                if (!Inked(*english, x, y)) continue;
                const bool here = covered[size_t(y) * kAtlasW + x] >> f & 1;
                anywhere += here;
                if (y / kRow != face_band[f]) continue;
                ++ink;
                on += here;
            }
        if (ink && on * 10 >= ink * 9) own[size_t(face_band[f])] |= uint64_t(1) << f;
        // Every other face is a black key's front face, blank in the game's own art.
        else CHECK(anywhere == 0);
    }
    for (int band = 0; band < 27; ++band) CHECK(band == 23 ? own[size_t(band)] == 0 : own[size_t(band)] != 0);

    std::vector<uint8_t> marks(size_t(kAtlasW) * kAtlasH, 0);
    size_t problems = 0, english_problems = 0;
    for (int band = 0; band < bands; ++band) {
        const BandFit pt = CheckBand(*portuguese, band, own[size_t(band)], inside, near, &marks);
        const BandFit en = CheckBand(*english, band, own[size_t(band)], inside, near, nullptr);
        problems += pt.clipped + pt.foreign;
        english_problems += en.clipped + en.foreign;
        if (pt.ink)
            std::printf("piano row %2d: ink %5zu columns %3d..%3d rows %4d..%4d%s%s", band, pt.ink, pt.left, pt.right,
                        pt.top, pt.bottom, own[size_t(band)] ? "" : " (no key shows it)", pt.clipped + pt.foreign ? "" : "\n");
        if (pt.clipped + pt.foreign) std::printf(": %zu clipped, %zu under another face\n", pt.clipped, pt.foreign);
        CHECK(pt.clipped == 0 && pt.foreign == 0);
        // Every key keeps a label.
        CHECK(band == 23 || band >= 27 || pt.ink >= 500);
    }
    // The game's own lettering meets the same rule.
    CHECK(english_problems == 0);
    // No speck a key shows: every piece of ink (eight neighbours) is at least a letter's dot.
    size_t specks = 0;
    {
        std::vector<uint8_t> seen(size_t(kAtlasW) * kAtlasH, 0);
        std::vector<std::pair<int, int>> stack;
        for (int y = 0; y < kAtlasH; ++y)
            for (int x = 0; x < kAtlasW; ++x) {
                if (seen[size_t(y) * kAtlasW + x] || !Inked(*portuguese, x, y)) continue;
                size_t size = 0;
                bool shown = false;
                seen[size_t(y) * kAtlasW + x] = 1;
                stack.assign(1, {x, y});
                while (!stack.empty()) {
                    const auto [px, py] = stack.back();
                    stack.pop_back();
                    ++size;
                    shown = shown || covered[size_t(py) * kAtlasW + px] != 0;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int nx = px + dx, ny = py + dy;
                            if (nx < 0 || ny < 0 || nx >= kAtlasW || ny >= kAtlasH || seen[size_t(ny) * kAtlasW + nx] ||
                                !Inked(*portuguese, nx, ny))
                                continue;
                            seen[size_t(ny) * kAtlasW + nx] = 1;
                            stack.emplace_back(nx, ny);
                        }
                }
                if (shown && size < 24) {
                    ++specks;
                    std::printf("piano speck of %zu pixels at %d, %d\n", size, x, y);
                }
            }
    }
    CHECK(specks == 0);
    std::printf("the Portuguese piano menu: %zu faces, %zu pixels of ink a key clips or another face shows (English: %zu)\n",
                faces.size(), problems, english_problems);

    const char* preview = std::getenv("CFB_LOCALIZATION_PREVIEW_DIR");
    if (!preview || !*preview) return;
    const fs::path dir = cfb::PathFromUtf8(preview);
    std::error_code ec;
    fs::create_directories(dir, ec);
    // The atlas over the menu's dark ground; then tinted by what samples each pixel (green: the label's own keys, red:
    // another face), with the ink the rule refuses in yellow.
    const auto pixel = [&](const eg::Atlas& atlas, int x, int y, const uint8_t ground[3], uint8_t* out) {
        const uint8_t* p = &atlas[(size_t(y) * kAtlasW + x) * 4];
        for (int c = 0; c < 3; ++c) out[c] = uint8_t((p[c] * p[3] + ground[c] * (255 - p[3])) / 255);
    };
    std::vector<uint8_t> plain(size_t(kAtlasW) * kAtlasH * 3), tinted(plain.size());
    for (int y = 0; y < kAtlasH; ++y)
        for (int x = 0; x < kAtlasW; ++x) {
            const size_t i = size_t(y) * kAtlasW + x;
            static constexpr uint8_t kGround[3] = {60, 40, 60}, kOwn[3] = {30, 80, 40}, kOther[3] = {110, 30, 30},
                                     kNone[3] = {40, 40, 40};
            pixel(*portuguese, x, y, kGround, &plain[i * 3]);
            const uint64_t mine = own[size_t(y / kRow)];
            const uint8_t* ground = covered[i] & ~mine ? kOther : covered[i] & mine ? kOwn : kNone;
            pixel(*portuguese, x, y, ground, &tinted[i * 3]);
            if (marks[i]) tinted[i * 3] = 255, tinted[i * 3 + 1] = 230, tinted[i * 3 + 2] = 0;
        }
    WritePng(dir / "piano_built_ptbr.png", plain, kAtlasW, kAtlasH);
    WritePng(dir / "piano_built_ptbr_faces.png", tinted, kAtlasW, kAtlasH);

    // One crop per key face (faces drawing the same pixels once), Portuguese left and English right; what the face does
    // not show is dimmed.
    std::vector<std::pair<int, size_t>> crops;
    std::set<std::vector<int>> seen;
    for (size_t f = 0; f < faces.size(); ++f) {
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (size_t k = 0; k + 1 < faces[f].corners.size(); k += 2) {
            x0 = std::min(x0, faces[f].corners[k]);
            x1 = std::max(x1, faces[f].corners[k]);
            y0 = std::min(y0, faces[f].corners[k + 1]);
            y1 = std::max(y1, faces[f].corners[k + 1]);
        }
        if (seen.insert({int(std::lround(x0)), int(std::lround(y0)), int(std::lround(x1)), int(std::lround(y1))}).second)
            crops.emplace_back(int(y0), f);
    }
    std::sort(crops.begin(), crops.end());
    constexpr int kSheetW = 2 * 820 + 12, kGap = 8;
    std::vector<uint8_t> sheet;
    int sheet_h = 0;
    for (const auto& crop : crops) {
        const size_t f = crop.second;
        int x0 = kAtlasW, y0 = kAtlasH, x1 = 0, y1 = 0;
        for (size_t k = 0; k + 1 < faces[f].corners.size(); k += 2) {
            x0 = std::min(x0, std::max(0, int(std::floor(faces[f].corners[k])) - 4));
            x1 = std::max(x1, std::min(kAtlasW - 1, int(std::ceil(faces[f].corners[k])) + 4));
            y0 = std::min(y0, std::max(0, int(std::floor(faces[f].corners[k + 1])) - 4));
            y1 = std::max(y1, std::min(kAtlasH - 1, int(std::ceil(faces[f].corners[k + 1])) + 4));
        }
        x1 = std::min(x1, x0 + 819);
        const int h = y1 - y0 + 1;
        sheet.resize(size_t(kSheetW) * (sheet_h + h + kGap) * 3, 20);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x <= x1 - x0; ++x) {
                const size_t i = size_t(y0 + y) * kAtlasW + x0 + x;
                const bool shown = covered[i] >> f & 1;
                static constexpr uint8_t kShown[3] = {60, 40, 60}, kHidden[3] = {25, 25, 25};
                for (int side = 0; side < 2; ++side) {
                    uint8_t* out = &sheet[(size_t(sheet_h + y) * kSheetW + side * 832 + x) * 3];
                    pixel(side ? *english : *portuguese, x0 + x, y0 + y, shown ? kShown : kHidden, out);
                    if (!shown)
                        for (int c = 0; c < 3; ++c) out[c] = uint8_t(out[c] / 3 + (c == 0 ? 40 : 0));
                    if (!side && marks[i]) out[0] = 255, out[1] = 230, out[2] = 0;
                }
            }
        sheet_h += h + kGap;
    }
    WritePng(dir / "piano_keys_ptbr.png", sheet, kSheetW, uint32_t(sheet_h));
}

// The title screen's prompt in the Portuguese overlay: every mip level the game samples is the Portuguese text, halved
// level by level, with nothing of the English text left.
void TestPortugueseTitle(const fs::path& app0, cfb::prompts::CpkArchive& archive) {
    namespace ts = cfb::title_screen;
    std::string error;
    std::vector<std::pair<char, ts::Texture>> textures;
    std::optional<Image> english;
    for (const ts::Entry& entry : ts::Entries()) {
        const cfb::prompts::CpkEntry* found = archive.Find(entry.path);
        std::optional<Image> data = found ? archive.Read(*found, 16u << 20, &error) : std::nullopt;
        std::optional<ts::Texture> texture = data ? ts::DecodeTexture(*data, &error) : std::nullopt;
        CHECK(texture.has_value());
        if (!texture) return;
        textures.emplace_back(entry.language, std::move(*texture));
        if (entry.language == 0) english = std::move(data);
    }
    const std::optional<ts::Texture> composed = ts::ComposePortuguese(
        [&](char language) -> const ts::Texture* {
            for (const auto& [letter, texture] : textures)
                if (letter == language) return &texture;
            return nullptr;
        },
        &error);
    const std::optional<cfb::prompts::Installation> installation = cfb::exit_game::BuildInstallation(app0, 'P', &error);
    CHECK(composed.has_value() && english.has_value() && installation.has_value());
    if (!composed || !english || !installation) return;
    const Image* built = nullptr;
    for (const cfb::prompts::FilePatch& patch : installation->archives.front().overlay.patches)
        if (patch.label == ts::Entries().front().path) built = &patch.data;
    CHECK(built != nullptr);
    if (!built) return;
    const uint32_t levels = ts::MipLevels(*built);
    CHECK(levels >= 2 && levels == ts::MipLevels(*english));
    ts::Texture expected = *composed;
    const char* preview = std::getenv("CFB_LOCALIZATION_PREVIEW_DIR");
    for (uint32_t level = 0, w = ts::kWidth, h = ts::kHeight; level < levels; ++level, w /= 2, h /= 2) {
        const std::optional<ts::Texture> got = ts::DecodeTexture(*built, &error, level), was = ts::DecodeTexture(*english, &error, level);
        CHECK(got && was && got->size() == expected.size());
        if (!got || !was || got->size() != expected.size()) return;
        size_t stray = 0, missing = 0, english_ink = 0, kept = 0;
        int worst = 0;
        for (size_t i = 3; i < got->size(); i += 4) {
            const int a = (*got)[i], e = expected[i], o = (*was)[i];
            worst = std::max(worst, std::abs(a - e));
            stray += a > 64 && e < 16;
            missing += e > 192 && a < 64;
            // English ink where the Portuguese text has none: what the English prompt would leave behind.
            english_ink += o > 64 && e < 16;
            kept += o > 64 && e < 16 && a > 32;
        }
        std::printf("title level %u (%u x %u): %zu pixels off the Portuguese text, %zu missing, largest difference %d, "
                    "%zu of %zu English-only pixels left\n",
                    level, w, h, stray, missing, worst, kept, english_ink);
        CHECK(stray == 0 && missing == 0 && worst <= 64 && english_ink > 0 && kept == 0);
        if (preview && *preview) {
            std::vector<uint8_t> rgb(size_t(w) * h * 3);
            for (size_t p = 0; p < size_t(w) * h; ++p)
                for (int c = 0; c < 3; ++c)
                    rgb[p * 3 + c] = uint8_t(((*got)[p * 4 + c] * (*got)[p * 4 + 3] + (c == 1 ? 40 : 60) * (255 - (*got)[p * 4 + 3])) / 255);
            WritePng(cfb::PathFromUtf8(preview) / ("title_ptbr_level" + std::to_string(level) + ".png"), rgb, w, h);
        }
        if (level + 1 < levels) expected = ts::Halve(expected, w, h);
    }
}

void TestRealGame(const fs::path& base) {
    using namespace cfb;
    const char* root = std::getenv("CFB_GAME_ROOT");
    if (!root || !*root) {
        std::puts("CFB_GAME_ROOT not set: the label was not made from the game's files");
        return;
    }
    const fs::path app0 = fs::path(root);
    prompts::CpkArchive archive;
    std::string error;
    if (!archive.Open(app0 / "data" / "Model.cpk", &error)) {
        std::printf("FAIL: Model.cpk: %s\n", error.c_str());
        ++g_failures;
        return;
    }
    const auto read = [&](const exit_game::Entry& e) {
        const prompts::CpkEntry* found = archive.Find(e.path);
        return found ? archive.Read(*found, 16u << 20, &error) : std::optional<Image>();
    };
    // The label follows the text language setting alone: each of the five supported text languages has its label and
    // a voice language key changes nothing.
    size_t languages = 0;
    for (const TextLanguage& text : kTextLanguages) {
        const fs::path settings = base / "language.ini";
        std::ofstream(settings) << "voice_language = japanese\ntext_language = " << text.key << "\n";
        const char letter = prompts::LanguageLetter(cfb_text_language(Utf8(settings).c_str()));
        const char expected = text.key == "french" ? 'F' : text.key == "italian" ? 'I' : text.key == "german" ? 'G' : text.key == "spanish" ? 'S' : 0;
        CHECK(letter == expected && exit_game::EntryOfLanguage(letter) != nullptr);
        CHECK(letter == 0 || !exit_game::LocalizedSources(letter).empty());
        ++languages;
    }
    CHECK(languages == 6 && exit_game::Entries().size() == 5);
    const std::optional<Image> english = read(exit_game::Entries()[0]);
    CHECK(english.has_value() && english->size() == 10436800 && prompts::Crc32(*english) == exit_game::Entries()[0].crc);
    if (!english) return;
    std::optional<exit_game::Label> label = exit_game::ComposeLabel(*english, &error);
    CHECK(label.has_value());
    if (!label) return;
    // The composed label is only English letters set inside the slot: its ink stays off the slot's edges and has the
    // letters' own pixel count (E 4072, x 1033, i 505 + 243, t 1313, G 4566, ame 5065).
    const exit_game::Rect r = label->rect;
    CHECK(r.x == exit_game::kSlot.x && r.y == exit_game::kSlot.y && r.w == 768 && r.h == 144 &&
          label->rgba.size() == size_t(r.w) * r.h * 4);
    size_t ink = 0;
    uint32_t left = r.w, right = 0, top = r.h, bottom = 0;
    for (uint32_t y = 0; y < r.h; ++y)
        for (uint32_t x = 0; x < r.w; ++x) {
            if (label->rgba[(size_t(y) * r.w + x) * 4 + 3] <= 8) continue;
            ++ink;
            left = std::min(left, x);
            right = std::max(right, x);
            top = std::min(top, y);
            bottom = std::max(bottom, y);
        }
    CHECK(ink == 4072 + 1033 + 505 + 243 + 1313 + 4566 + 5065);
    CHECK(prompts::Crc32(label->rgba) == 0xc9517c77);
    CHECK(left == 12 && right > 500 && right < 700 && top >= 8 && bottom < r.h - 2);
    // Above the slot's own rows nothing is drawn: 752 + top is the label's cap height row, and it stays within the
    // rows every language leaves free (749 to 898).
    CHECK(r.y + top >= 749 && r.y + bottom < 898);

    TestLocalizedLabels(read, *label, error);
    TestPortugueseMenu(app0, *english);
    TestPortugueseTitle(app0, archive);
    for (const exit_game::Entry& entry : exit_game::Entries()) {
        const std::optional<Image> original = read(entry);
        CHECK(original.has_value() && original->size() == entry.size && prompts::Crc32(*original) == entry.crc);
        if (!original) continue;
        std::optional<Image> painted = exit_game::PaintLabel(*original, *label, &error);
        CHECK(painted.has_value());
        if (!painted) continue;
        // The slot's block rows changed and nothing else.
        size_t first = SIZE_MAX, last = 0, differing = 0;
        for (size_t i = 0; i < original->size(); ++i) {
            if ((*original)[i] == (*painted)[i]) continue;
            ++differing;
            first = std::min(first, i);
            last = std::max(last, i);
        }
        const size_t atlas = 0x39 + 128;
        CHECK(differing > 1000 && first >= atlas + size_t(188) * 256 * 16 && last < atlas + size_t(224) * 256 * 16);
        // The slot is no longer empty: painting twice is refused.
        CHECK(!exit_game::PaintLabel(*painted, *label, &error).has_value());
    }
    // A changed file is not the game's: refused before any label is made.
    Image altered = *english;
    altered[altered.size() / 2] ^= 1;
    CHECK(!exit_game::ComposeLabel(altered, &error).has_value() && error.find("not the supported game's") != std::string::npos);

    // The installation for every text language: the archive's table of contents row and the painted entry, nothing more.
    for (char language : {'\0', 'F', 'G', 'I', 'S'}) {
        std::optional<prompts::Installation> installation = exit_game::BuildInstallation(app0, language, &error);
        CHECK(installation.has_value());
        if (!installation) continue;
        CHECK(installation->entries == 1 && installation->archives.size() == 1 &&
              installation->archives[0].guest == "/app0/data/Model.cpk" && installation->bytes == 10436800);
        CHECK(installation->archives[0].overlay.length > archive.length() &&
              installation->archives[0].overlay.patches.size() == 2);
    }
    // The game's loader entry on the real game: one overlay registered, none when it cannot.
    const size_t before = runtime_file_overlay_count();
    CHECK(cfb_exit_game_art_install(nullptr, FolderOf(app0).c_str(), 1) == 1 && runtime_file_overlay_count() == before + 1);
    runtime_file_overlay_truncate(before);
    // Each text language setting registers its own overlay, whatever the voice language key says.
    for (const TextLanguage& text : kTextLanguages) {
        const fs::path settings = base / "language.ini";
        std::ofstream(settings) << "voice_language = japanese\ntext_language = " << text.key << "\n";
        CHECK(cfb_exit_game_art_install(Utf8(settings).c_str(), FolderOf(app0).c_str(), 1) == 1 &&
              runtime_file_overlay_count() == before + 1);
        runtime_file_overlay_truncate(before);
    }}

// ---------------------------------------------------------------------------------------------------------------------
// How the loader, the online hook and the window use it: sources read, never changed.

std::string ReadSource(const char* relative) {
    std::ifstream in(fs::path(CFB_SOURCE_DIR) / relative, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

size_t Find(const std::string& text, const std::string& what, size_t from = 0) {
    return text.find(what, from);
}

void TestWiring() {
    const std::string loader = ReadSource("src/loader.c");
    CHECK(!loader.empty());
    const size_t planned = Find(loader, "plan_game_patches(image,size,known_build");
    const size_t exit_plan = Find(loader, "plan_exit_game(image,size,game_build.key,settings_file,app0,relocs,nr,&game_patches)");
    const size_t memory = Find(loader, "runtime_memory_prepare()");
    CHECK(planned != std::string::npos && exit_plan > planned && memory > exit_plan);
    CHECK(Find(loader, "!cpu_only && !check_imports && known_build &&") != std::string::npos);
    const size_t relocation_loop = Find(loader, "memcpy(image + relocs[i].target, &value, 8);");
    const size_t apply_main = Find(loader, "cfb_patch_apply(image,size,&game_patches,error,sizeof(error))");
    const size_t apply_exit = Find(loader, "if (exit_planned) apply_exit_game(image,size,settings_file,app0);");
    const size_t online = Find(loader, "if (runtime_online_active()) {");
    const size_t protect = Find(loader, "protect(image, round_page(size), 0);");
    CHECK(relocation_loop < apply_main && apply_main < apply_exit && apply_exit < online && online < protect);
    // The table is written before the changes that use it, the host is registered with them, and a failure takes the
    // label's overlay off again.
    const size_t write = Find(loader, "cfb_exit_game_write_table(image,size,exit_sites");
    const size_t patch = Find(loader, "cfb_patch_apply(image,size,&exit_plan.patches");
    const size_t host = Find(loader, "cfb_exit_game_set_host(cfbgpu_request_close);");
    const size_t truncate = Find(loader, "runtime_file_overlay_truncate(exit_overlay_mark);");
    CHECK(write != std::string::npos && write < patch && patch < host && host < truncate);
    // The plan comes before the label, and the label before anything is written.
    const size_t verified = Find(loader, "cfb_exit_game_plan(image,size,exit_sites,&exit_plan");
    const size_t art = Find(loader, "cfb_exit_game_art_install(settings_file,app0,1)");
    CHECK(verified != std::string::npos && verified < art && Find(loader, "cfb_exit_game_check_relocations(&exit_plan") < art &&
          Find(loader, "cfb_patch_merge(&scratch,&exit_plan.patches") < art);
    for (const char* forbidden : {"TerminateProcess", "ExitProcess", "TerminateThread", "pthread_cancel"}) {
        const size_t at = Find(loader, "static void apply_exit_game");
        CHECK(Find(loader.substr(at, 1200), forbidden) == std::string::npos);
    }

    const std::string online_menu = ReadSource("src/runtime_online_menu.cpp");
    CHECK(Find(online_menu, "cfb_exit_game_main_menu(cfb_exit_game_sites(g_sites->build), rva, count)") != std::string::npos);
    CHECK(Find(online_menu, "rva == 0x83b4d0 && count == 5") == std::string::npos);

    const std::string window = ReadSource("gpu/shim/window.cpp");
    const size_t poll = Find(window, "bool WindowSDL::PollEvents() {\n    PollExitRequest();");
    CHECK(poll != std::string::npos && Find(window, "runtime_savedata_pending()") != std::string::npos);
    // The window's own close takes the same request, so it cannot cut a save short either.
    const size_t close = Find(window, "case SDL_EVENT_WINDOW_CLOSE_REQUESTED:");
    CHECK(close != std::string::npos && Find(window, "exit_request.Request();", close) < Find(window, "break;", close));
    CHECK(Find(window, "is_open = false;") == std::string::npos);
    CHECK(Find(window, "is_open.exchange(false)") != std::string::npos && Find(window, "return is_open;") > poll);
    const std::string gpu = ReadSource("gpu/shim/cfbgpu.cpp");
    const size_t closed = Find(gpu, "while (window->PollEvents()) {");
    const size_t log = Find(gpu, "LOG_INFO(Frontend, \"Window closed by user\");", closed);
    const size_t leave = Find(gpu, "if (runtime_online_leave) runtime_online_leave();", log);
    const size_t clean = Find(gpu, "runtime_log_mark_clean_exit();", leave);
    const size_t exited = Find(gpu, "std::_Exit(0);", clean);
    CHECK(closed != std::string::npos && log > closed && leave > log && clean > leave && exited > clean);
    CHECK(Find(gpu, "return g_window && g_window->RequestClose() ? 1 : 0;") != std::string::npos);
    CHECK(Find(ReadSource("src/cfbgpu.h"), "int cfbgpu_request_close(void);") != std::string::npos);

    // No new way to end the process, and nothing starts a window or sound.
    for (const char* file : {"src/exit_game.c", "launcher/exit_game_art.cpp", "launcher/exit_game_install.cpp",
                             "gpu/shim/cfb_exit_request.h"}) {
        const std::string text = ReadSource(file);
        CHECK(!text.empty());
        for (const char* forbidden : {"TerminateProcess", "ExitProcess", "TerminateThread", "_exit(", "_Exit(", "abort(",
                                      "quick_exit", "pthread_cancel", "SDL_Quit", "SDL_CreateWindow", "CreateProcess"})
            CHECK(Find(text, forbidden) == std::string::npos);
    }
}

constexpr const char* kRootPrefix = "cfb_exit_game_tests_";

bool SafeRoot(const fs::path& root) {
    std::error_code ec;
    const fs::path temp = fs::weakly_canonical(fs::temp_directory_path(ec), ec);
    if (ec || temp.empty() || root.parent_path() != temp || root.filename().string().rfind(kRootPrefix, 0) != 0) return false;
    const fs::path source = fs::weakly_canonical(CFB_SOURCE_DIR, ec);
    const auto inside = [](const fs::path& path, const fs::path& folder) {
        std::error_code error;
        const fs::path relative = fs::relative(path, folder, error);
        return !error && !relative.empty() && *relative.begin() != "..";
    };
    return !ec && !inside(root, source) && !inside(source, root);
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::error_code ec;
    const fs::path base =
        fs::weakly_canonical(fs::temp_directory_path(ec), ec) / (std::string(kRootPrefix) + std::to_string(_getpid()));
    if (!SafeRoot(base) || (fs::exists(base, ec) && !fs::remove_all(base, ec)) || !fs::create_directories(base, ec)) {
        std::printf("FAIL: could not create an isolated temporary folder\n");
        return 1;
    }
    TestSites();
    TestPlan();
    TestTable();
    TestRefusals();
    TestMainMenuDetection();
    TestRequest();
    TestWindowRequest();
    TestRealImage();
    TestPaintLabel();
    TestInstallFallbacks(base);
    TestRealGame(base);
    TestWiring();
    if (SafeRoot(base)) fs::remove_all(base, ec);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
