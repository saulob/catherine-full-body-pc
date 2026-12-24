// Focused headless tests for Brazilian Portuguese (pt-BR) localization infrastructure:
// settings persistence, UI text table, BMD/BF/EX2B/MailData/NetworkMessage rebuilds, overflow rejection,
// SHA-256 fallback, and (when CFB_GAME_ROOT is set) read-only overlay composition on the real game files.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <regex>
#include <set>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include <zlib.h>

#include "cfb_frame_rate.h"
#include "cfb_launcher.h"
#include "cfb_keyboard_player.h"
#include "cfb_pad_assign.h"
#include "cfb_pad_bindings.h"
#include "options.h"
#include "render_resolution.h"
#include "artwork_text.h"
#include "cfb_ui_text.h"
#include "controller_prompts.h"
#include "crypto.h"
#include "exit_game_art.h"
#include "game_translation.h"
#include "localization/ui_text.h"
#include "native_text_check.h"
#include "view_model_audit.h"
#include "net/json.h"
#include "prompt_archive.h"
#include "settings.h"
#include "title_menu_ptbr.h"
#include "title_screen_art.h"
#include "utf8.h"

namespace {

int g_failures = 0;

void Check(bool ok, const char* expr, int line) {
    if (!ok) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

std::string Sha256Hex(std::string_view text) {
    uint8_t digest[32] = {};
    cfb::crypto::Sha256(reinterpret_cast<const uint8_t*>(text.data()), text.size(), digest);
    return cfb::net::hex_encode(digest, sizeof(digest));
}

bool ValidUtf8AndNoMojibake(std::string_view s) {
    for (size_t i = 0; i < s.size();) {
        const uint8_t b0 = uint8_t(s[i]);
        if (b0 < 0x80) {
            ++i;
            continue;
        }
        if ((b0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
            const uint8_t b1 = uint8_t(s[i + 1]);
            if ((b1 & 0xC0) != 0x80) return false;
            const uint32_t cp = ((uint32_t(b0 & 0x1F) << 6) | uint32_t(b1 & 0x3F));
            if (cp < 0x80) return false;
            // Reject UTF-8 read back as Latin-1: U+00C3 followed by a continuation-range character.
            if (cp == 0xC3 && i + 2 < s.size() && (uint8_t(s[i + 2]) & 0xC0) == 0x80) return false;
            i += 2;
            continue;
        }
        if ((b0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
            const uint8_t b1 = uint8_t(s[i + 1]), b2 = uint8_t(s[i + 2]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
            const uint32_t cp = (uint32_t(b0 & 0x0F) << 12) | (uint32_t(b1 & 0x3F) << 6) | uint32_t(b2 & 0x3F);
            if (cp < 0x800 || cp == 0xFFFD) return false;
            i += 3;
            continue;
        }
        return false;
    }
    return true;
}

void PushLe16(cfb::prompts::Bytes& out, uint16_t v) {
    out.push_back(uint8_t(v & 0xFF));
    out.push_back(uint8_t((v >> 8) & 0xFF));
}

void PushLe32(cfb::prompts::Bytes& out, uint32_t v) {
    out.push_back(uint8_t(v & 0xFF));
    out.push_back(uint8_t((v >> 8) & 0xFF));
    out.push_back(uint8_t((v >> 16) & 0xFF));
    out.push_back(uint8_t((v >> 24) & 0xFF));
}

void PutLe32(cfb::prompts::Bytes& out, size_t at, uint32_t v) {
    out[at] = uint8_t(v & 0xFF);
    out[at + 1] = uint8_t((v >> 8) & 0xFF);
    out[at + 2] = uint8_t((v >> 16) & 0xFF);
    out[at + 3] = uint8_t((v >> 24) & 0xFF);
}

cfb::prompts::Bytes MakeSyntheticBmd(const std::string& name, const std::string& ascii_text,
                                     const std::string& second_line = {}) {
    // 1 entry, 1 page: {D841} + ascii_text, NUL, an optional second line and NUL, then the {D821} that ends the page
    cfb::prompts::Bytes buf(0x2C, 0);
    const size_t entry_pos = buf.size();
    PushLe32(buf, 0); // dialogue
    const size_t npos = buf.size();
    buf.resize(npos + 32, 0);
    std::memcpy(buf.data() + npos, name.data(), std::min<size_t>(name.size(), 32));
    PushLe16(buf, 1);      // 1 page
    PushLe16(buf, 0xFFFF); // no speaker
    const size_t ptr_pos = buf.size();
    PushLe32(buf, 0);
    const size_t text_pos = buf.size();
    PushLe16(buf, 0xD841);
    for (char c : ascii_text) PushLe16(buf, uint8_t(c));
    PushLe16(buf, 0);
    if (!second_line.empty()) {
        for (char c : second_line) PushLe16(buf, uint8_t(c));
        PushLe16(buf, 0);
    }
    PushLe16(buf, 0xD821);
    PushLe16(buf, 0);
    while (buf.size() & 3) buf.push_back(0);
    const size_t rel_off = buf.size();
    // Pointer slots 0x00, 0x08, 0x10 and the page pointer, as the game's compressed relocation table.
    const uint8_t relocs[4] = {0x00, 0x04, 0x04, uint8_t((ptr_pos - 0x18 - 0x10) >> 1)};
    buf.insert(buf.end(), relocs, relocs + 4);
    PutLe32(buf, 0x00, 0x12345678u);
    PutLe32(buf, 0x04, 0x00010000u);
    PutLe32(buf, 0x0C, uint32_t(buf.size()));
    PutLe32(buf, 0x10, uint32_t(rel_off));
    PutLe32(buf, 0x14, 4);
    PutLe32(buf, 0x18, 0x10);
    PutLe32(buf, 0x1C, 1);
    PutLe32(buf, 0x20, uint32_t(rel_off - 0x18));
    PutLe32(buf, 0x24, 0);
    PutLe32(buf, 0x28, uint32_t(entry_pos - 0x18));
    PutLe32(buf, ptr_pos, uint32_t(text_pos - 0x18));
    return buf;
}

cfb::prompts::Bytes MakeSyntheticNetworkBin(const std::vector<std::pair<uint32_t, std::string>>& rows) {
    const size_t hdr = 16 + rows.size() * 8;
    cfb::prompts::Bytes out(hdr, 0);
    PutLe32(out, 0, 1);
    PutLe32(out, 4, uint32_t(rows.size()));
    for (size_t i = 0; i < rows.size(); ++i) {
        PutLe32(out, 16 + i * 8, rows[i].first);
        PutLe32(out, 20 + i * 8, uint32_t(out.size()));
        out.insert(out.end(), rows[i].second.begin(), rows[i].second.end());
        out.push_back(0);
    }
    return out;
}

cfb::prompts::Bytes MakeSyntheticMailDat(const std::string& sender, const std::string& subject) {
    cfb::prompts::Bytes out(0x84 + 0x65D0, 0);
    out[3] = 1; // big-endian record count = 1
    // Fill sender (0x0028, cap 40) and subject (0x0050, cap 96)
    auto write_slot = [&](size_t off, size_t cap, const std::string& s) {
        const size_t base = 0x84 + off;
        for (size_t i = 0; i < s.size(); ++i) {
            out[base + i * 2] = uint8_t(s[i]);
            out[base + i * 2 + 1] = 0;
        }
        out[base + s.size() * 2] = 0;
        out[base + s.size() * 2 + 1] = 0;
        for (size_t p = (s.size() + 1) * 2; p + 1 < cap; p += 2) {
            out[base + p] = 0xFE;
            out[base + p + 1] = 0xFE;
        }
    };
    write_slot(0x0028, 40, sender);
    write_slot(0x0050, 96, subject);
    return out;
}

void TestSettingsAndLanguages() {
    using namespace cfb;
    CHECK(IsValidSetting(kTextLanguageKey, "pt-BR"));
    CHECK(IsValidSetting(kTextLanguageKey, "english"));
    CHECK(IsValidSetting(kTextLanguageKey, "french"));
    CHECK(IsValidSetting(kTextLanguageKey, "italian"));
    CHECK(IsValidSetting(kTextLanguageKey, "german"));
    CHECK(IsValidSetting(kTextLanguageKey, "spanish"));
    CHECK(!IsValidSetting(kTextLanguageKey, "klingon"));

    CHECK(SystemLanguageOf("english") == 1);
    CHECK(SystemLanguageOf("pt-BR") == 1);
    CHECK(SystemLanguageOf("french") == 2);
    CHECK(SystemLanguageOf("spanish") == 3);
    CHECK(SystemLanguageOf("german") == 4);
    CHECK(SystemLanguageOf("italian") == 5);
    CHECK(IsPortugueseBrazil("pt-BR"));
    CHECK(!IsPortugueseBrazil("english"));

    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("cfb_loc_test_settings_" + std::to_string(std::random_device()()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path ini = dir / "cfb.ini";
    {
        LauncherSettings s(ini);
        s.Set(kTextLanguageKey, kPortugueseBrazilKey);
        CHECK(s.Save());
    }
    {
        LauncherSettings s(ini);
        CHECK(s.Get(kTextLanguageKey, kDefaultTextLanguage) == "pt-BR");
        CHECK(cfb_text_language(Utf8(ini).c_str()) == 1);
        CHECK(cfb_text_language_is_pt_br(Utf8(ini).c_str()) == 1);
    }
    std::filesystem::remove_all(dir, ec);
}

void TestUiTextTable() {
    using namespace cfb;
    const localization::UiTextTable& table = localization::PortugueseBrazilUiText();
    CHECK(table.errors.empty());
    CHECK(table.rows.size() >= 60);
    for (const localization::UiTextRow& row : table.rows) {
        CHECK(ValidUtf8AndNoMojibake(row.english));
        CHECK(ValidUtf8AndNoMojibake(row.text));
    }

    localization::SetActiveLanguage("english");
    CHECK(std::string(Tr("Play")) == "Play");
    CHECK(std::string(cfb_ui_text("Friends")) == "Friends");

    const std::pair<std::string_view, std::string_view> invite_translations[] = {
        {"english", "Invite Friend"},
        {"french", "Inviter un ami"},
        {"italian", "Invita un amico"},
        {"german", "Freund einladen"},
        {"spanish", "Invitar a un amigo"},
        {"pt-BR", "Convidar amigo"},
        {"unknown", "Invite Friend"},
    };
    for (const auto& [language, label] : invite_translations) {
        localization::SetActiveLanguage(language);
        CHECK(CfbUiTextValue("Invite Friend") == label);
        CHECK(std::string_view(cfb_ui_text("Invite Friend")) == label);
    }

    localization::SetActiveLanguage("pt-BR");
    CHECK(std::string(Tr("Play")) == "Jogar");
    CHECK(std::string(Tr("Graphics")) == "Gr\xC3\xA1" "ficos");
    CHECK(std::string(Tr("Friends")) == "Amigos");
    CHECK(std::string(Tr("Invite Friend")) == "Convidar amigo");
    CHECK(std::string(Tr("Accept")) == "Aceitar");
    CHECK(std::string(Tr("Decline")) == "Recusar");
    CHECK(std::string(Tr("Bug Report")) == "Relatar erro");
    CHECK(std::string(Tr("Trophies")) == "Trof\xC3\xA9" "us");
    CHECK(TrValue("Cannot write cfb.ini.") == "N\xC3\xA3" "o foi poss\xC3\xAD" "vel gravar cfb.ini.");
    CHECK(CfbUiTextValue("Connection failed: timeout") == "Falha na conex\xC3\xA3" "o: timeout");
    CHECK(std::string(Tr("Multiplayer Invitation")) == "Convite multijogador");
    CHECK(std::string(Tr("Join a Friend's Room")) == "Entrar na sala de um amigo");
    CHECK(std::string(Tr("%s  Accept       %s  Decline")) == "%s  Aceitar       %s  Recusar");
    CHECK(CfbUiTextValue("Alex invited you to a Ranked Match.") == "Alex convidou voc\xC3\xAA para uma Partida ranqueada.");
    CHECK(std::string(Tr("Readouts and how the game starts.")) == "Indicadores e como o jogo inicia.");
    CHECK(std::string(Tr("Sponsor on GitHub")) == "Patrocinar no GitHub");
    CHECK(std::string(Tr("Reinstall game...")) == "Reinstalar jogo...");
    CHECK(std::string(localization::TranslateLauncherText("Could not start the game. timeout")) ==
          "N\xC3\xA3o foi poss\xC3\xADvel iniciar o jogo. timeout");
    CHECK(std::string(localization::TranslateLauncherText("Tested 5 min ago")) == "Testado h\xC3\xA1 5 min");
    localization::SetActiveLanguage("english");
}

// ---- Source coverage of the launcher and port UI text ----

namespace audit {

struct Literal {
    size_t begin = 0, end = 0; // the whole run of adjacent literals, quotes included
    std::string text;
};

struct Source {
    std::string name;
    std::string masked; // comments blanked and literal contents replaced, so offsets match the file
    std::vector<Literal> literals;
    std::vector<size_t> line_starts;

    size_t Line(size_t at) const {
        return size_t(std::upper_bound(line_starts.begin(), line_starts.end(), at) - line_starts.begin()) + 1;
    }
    const Literal* LiteralAt(size_t at) const {
        for (const Literal& l : literals)
            if (l.begin == at) return &l;
        return nullptr;
    }
};

std::string Decode(std::string_view body) {
    std::string out;
    for (size_t i = 0; i < body.size(); ++i) {
        if (body[i] != '\\' || i + 1 >= body.size()) {
            out.push_back(body[i]);
            continue;
        }
        const char c = body[++i];
        if (c == 'n') out.push_back('\n');
        else if (c == 't') out.push_back('\t');
        else if (c == 'x') {
            unsigned v = 0;
            while (i + 1 < body.size() && std::isxdigit(static_cast<unsigned char>(body[i + 1])))
                v = v * 16 + unsigned(std::stoi(std::string(1, body[++i]), nullptr, 16));
            out.push_back(char(v));
        } else out.push_back(c);
    }
    return out;
}

std::optional<Source> Load(const std::filesystem::path& path, std::string name) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    Source s;
    s.name = std::move(name);
    s.masked.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    std::string& t = s.masked;
    for (size_t i = 0; i < t.size(); ++i)
        if (t[i] == '\n') s.line_starts.push_back(i + 1);
    for (size_t i = 0; i < t.size();) {
        if (t.compare(i, 2, "//") == 0) {
            while (i < t.size() && t[i] != '\n') t[i++] = ' ';
        } else if (t.compare(i, 2, "/*") == 0) {
            const size_t end = std::min(t.find("*/", i + 2), t.size() - 2) + 2;
            for (; i < end; ++i)
                if (t[i] != '\n') t[i] = ' ';
        } else if (t[i] == 'R' && i + 1 < t.size() && t[i + 1] == '"' && (i == 0 || !std::isalnum(static_cast<unsigned char>(t[i - 1])))) {
            const size_t open = t.find('(', i);
            const std::string close = ")" + t.substr(i + 2, open - i - 2) + "\"";
            const size_t end = t.find(close, open) + close.size();
            for (; i < end; ++i)
                if (t[i] != '\n') t[i] = ' ';
        } else if (t[i] == '\'' && (i == 0 || !std::isxdigit(static_cast<unsigned char>(t[i - 1])))) {
            ++i;
            while (i < t.size() && t[i] != '\'') i += t[i] == '\\' ? 2 : 1;
            ++i;
        } else if (t[i] == '"') {
            Literal l;
            l.begin = i;
            for (;;) {
                const size_t open = i++;
                while (i < t.size() && t[i] != '"') i += t[i] == '\\' ? 2 : 1;
                l.text += Decode(std::string_view(t).substr(open + 1, i - open - 1));
                for (size_t k = open + 1; k < i && k < t.size(); ++k) t[k] = 'x';
                l.end = ++i;
                size_t next = i;
                while (next < t.size() && std::isspace(static_cast<unsigned char>(t[next]))) ++next;
                if (next >= t.size() || t[next] != '"') break;
                i = next;
            }
            s.literals.push_back(std::move(l));
        } else {
            ++i;
        }
    }
    return s;
}

struct Range {
    size_t begin, end;
};

size_t MatchingClose(const std::string& t, size_t open) {
    int depth = 0;
    for (size_t i = open; i < t.size(); ++i) {
        if (t[i] == '(' || t[i] == '{' || t[i] == '[') ++depth;
        else if ((t[i] == ')' || t[i] == '}' || t[i] == ']') && --depth == 0) return i;
    }
    return t.size();
}

// Splits [begin, end) at top-level occurrences of any of `separators`.
std::vector<Range> Split(const std::string& t, Range r, std::string_view separators) {
    std::vector<Range> parts;
    int depth = 0;
    size_t from = r.begin;
    for (size_t i = r.begin; i < r.end; ++i) {
        const char c = t[i];
        if (c == '(' || c == '{' || c == '[') ++depth;
        else if (c == ')' || c == '}' || c == ']') --depth;
        else if (depth == 0 && separators.find(c) != std::string_view::npos &&
                 !(c == ':' && ((i + 1 < r.end && t[i + 1] == ':') || (i > r.begin && t[i - 1] == ':')))) {
            parts.push_back({from, i});
            from = i + 1;
        }
    }
    parts.push_back({from, r.end});
    return parts;
}

Range Trim(const std::string& t, Range r) {
    while (r.begin < r.end && std::isspace(static_cast<unsigned char>(t[r.begin]))) ++r.begin;
    while (r.end > r.begin && std::isspace(static_cast<unsigned char>(t[r.end - 1]))) --r.end;
    return r;
}

bool HasWord(std::string_view text) {
    const size_t cut = text.find("##");
    text = text.substr(0, cut);
    for (size_t i = 0; i + 1 < text.size(); ++i)
        if (std::isalpha(static_cast<unsigned char>(text[i])) && std::isalpha(static_cast<unsigned char>(text[i + 1]))) return true;
    return false;
}

// The texts an argument can show: one per ternary branch, the operands of a '+' that are not literals as %s.
std::vector<std::string> Templates(const Source& s, Range arg) {
    std::vector<std::string> out;
    std::vector<Range> branches = Split(s.masked, Trim(s.masked, arg), "?");
    if (branches.size() > 1) {
        std::vector<Range> rest;
        for (const Range branch : Split(s.masked, {branches[1].begin, branches.back().end}, ":"))
            rest.push_back(Split(s.masked, branch, "?").back());
        branches = rest;
    }
    for (const Range branch : branches) {
        std::string text;
        bool literal = false;
        for (Range operand : Split(s.masked, Trim(s.masked, branch), "+")) {
            operand = Trim(s.masked, operand);
            std::string_view view = std::string_view(s.masked).substr(operand.begin, operand.end - operand.begin);
            for (const std::string_view wrap : {"std::string(", "std::string_view("})
                if (view.starts_with(wrap) && view.ends_with(")")) {
                    operand = Trim(s.masked, {operand.begin + wrap.size(), operand.end - 1});
                    view = std::string_view(s.masked).substr(operand.begin, operand.end - operand.begin);
                }
            if (view.ends_with(".c_str()") && view.starts_with("(")) {
                const std::vector<std::string> inner = Templates(s, {operand.begin + 1, operand.end - 9});
                out.insert(out.end(), inner.begin(), inner.end());
                continue;
            }
            const Literal* l = s.LiteralAt(operand.begin);
            if (l && l->end == operand.end) {
                text += l->text;
                literal = true;
            } else {
                text += "%s";
            }
        }
        if (literal && HasWord(text)) out.push_back(text);
    }
    return out;
}

struct Finding {
    std::string where, text;
};

struct Coverage {
    std::vector<Finding> required; // texts that reach a translating draw call
    std::vector<Finding> bypass;   // literals drawn without the translator
};

bool Identifier(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// Calls whose listed arguments the launcher's patched TRG draws through its translator (or that translate themselves).
const std::vector<std::pair<std::string, std::vector<int>>>& TranslatedCalls() {
    static const std::vector<std::pair<std::string, std::vector<int>>> calls = {
        {"Toggle", {0, 1, 4, 5}}, {"Choice", {0, 1}}, {"Combo", {0, 1}}, {"SliderInt", {0, 1}}, {"SliderFloat", {0, 1}},
        {"InputText", {0, 1, 3}}, {"Info", {0, 1}}, {"ButtonRow", {0, 1, 2}}, {"ConfirmRow", {0, 1, 2, 3, 4, 5}},
        {"FolderRow", {0, 1, 2}}, {"Row", {0, 1}}, {"RowLeft", {0, 1}}, {"RowEmphasized", {0, 1}}, {"Heading", {0}},
        {"Paragraph", {0}}, {"Help", {0}}, {"Section", {0}}, {"StatusCard", {1, 2}}, {"AccentButton", {0}},
        {"SponsorCard", {0, 1}}, {"KeyBindRow", {0, 1}}, {"SetStatus", {0}}, {"Tr", {0}}, {"TrValue", {0}}, {"T", {0}},
        {"cfb_ui_text", {0}}, {"CfbUiTextValue", {0}}, {"Show", {0, 1}}, {"ExplainInWindow", {1, 2}},
    };
    return calls;
}

// ImGui calls that draw their text as given.
constexpr std::string_view kRawImGui[] = {"Button", "Text", "TextUnformatted", "TextWrapped", "TextDisabled", "Selectable",
                                          "SetTooltip", "SetItemTooltip", "MenuItem", "Checkbox", "RadioButton",
                                          "CollapsingHeader", "SmallButton", "BulletText", "LabelText", "TextColored"};
constexpr std::string_view kTranslators[] = {"Tr(", "TrValue(", "T(", "cfb_ui_text(", "CfbUiTextValue(", "ui_text("};

bool InsideTranslator(const Source& s, size_t at, Range within) {
    for (const std::string_view name : kTranslators) {
        for (size_t p = s.masked.find(name, within.begin); p != std::string::npos && p < at; p = s.masked.find(name, p + 1)) {
            if (p > 0 && Identifier(s.masked[p - 1])) continue;
            if (MatchingClose(s.masked, p + name.size() - 1) > at) return true;
        }
    }
    return false;
}

void ScanCalls(const Source& s, bool bare_methods, Coverage& c) {
    const std::string& t = s.masked;
    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i] != '(' || i == 0) continue;
        size_t b = i;
        while (b > 0 && t[b - 1] == ' ') --b;
        size_t n = b;
        while (n > 0 && Identifier(t[n - 1])) --n;
        if (n == b) continue;
        const std::string name = t.substr(n, b - n);
        const bool imgui = n >= 7 && t.compare(n - 7, 7, "ImGui::") == 0;
        const bool method = n >= 1 && (t[n - 1] == '.' || (n >= 2 && t.compare(n - 2, 2, "->") == 0));
        const size_t close = MatchingClose(t, i);
        const std::vector<Range> args = Split(t, {i + 1, close}, ",");
        const std::string where = s.name + ":" + std::to_string(s.Line(i));
        if (imgui && std::find(std::begin(kRawImGui), std::end(kRawImGui), name) != std::end(kRawImGui)) {
            for (const Literal& l : s.literals) {
                if (l.begin <= i || l.end > close || !HasWord(l.text) || InsideTranslator(s, l.begin, {i, close})) continue;
                c.bypass.push_back({where, l.text});
            }
            // Text the call takes from a variable must be translated or marked Verbatim (a name, a path, a number).
            const bool colored = name == "TextColored";
            size_t at = colored ? 1 : 0;
            if (at < args.size()) {
                const Range first = Trim(t, args[at]);
                const bool format = s.LiteralAt(first.begin) != nullptr && s.LiteralAt(first.begin)->text == "%s";
                if (format && at + 1 < args.size()) ++at;
                const Range text = Trim(t, args[at]);
                const std::string_view view = std::string_view(t).substr(text.begin, text.end - text.begin);
                const bool literal = s.LiteralAt(text.begin) != nullptr;
                const bool wrapped = std::any_of(std::begin(kTranslators), std::end(kTranslators),
                                                 [&](std::string_view m) { return view.starts_with(m); }) ||
                                     view.starts_with("Verbatim(");
                const bool translated = view.find("Tr(") != std::string_view::npos || view.find("TrValue(") != std::string_view::npos;
                // The shared TRG component translates what it draws itself; the game's own prompts are the game's text.
                const bool exempt = s.name.starts_with("trg/") || s.name == "gpu/shim/cfb_overlay.cpp";
                const bool dynamic = !literal && !exempt && view.find(".c_str()") != std::string_view::npos;
                if (dynamic && !wrapped && !translated) c.bypass.push_back({where, "<" + std::string(view) + ">"});
            }
            continue;
        }
        for (const auto& [call, positions] : TranslatedCalls()) {
            if (name != call) continue;
            const bool free_function = call == "Tr" || call == "TrValue" || call == "T" || call == "cfb_ui_text" ||
                                       call == "CfbUiTextValue" || call == "ExplainInWindow";
            if (!free_function && !method && !bare_methods) continue;
            if (n >= 2 && t.compare(n - 2, 2, "::") == 0 && !free_function) continue;
            for (const int position : positions) {
                if (size_t(position) >= args.size()) continue;
                for (std::string& text : Templates(s, args[size_t(position)])) c.required.push_back({where, std::move(text)});
            }
            if ((call == "Choice" || call == "Combo") && args.size() > 4) {
                const Range options = Trim(t, args[4]);
                for (size_t o = t.find('{', options.begin + 1); o < options.end; o = t.find('{', MatchingClose(t, o) + 1)) {
                    const std::vector<Range> pair = Split(t, {o + 1, MatchingClose(t, o)}, ",");
                    if (pair.size() == 2)
                        for (std::string& text : Templates(s, pair[1])) c.required.push_back({where, std::move(text)});
                }
            }
        }
    }
}

// Values the pages hand to translating calls without a literal at the call: k...Help/Text/Note constants, returned
// texts, the pages' blurbs, PLAY's reasons and the view structs the pages draw. Each literal counts as the innermost
// initializer element holding it, with other operands of a '+' as %s.
Range ValueEnd(const std::string& t, size_t from) {
    size_t end = from;
    for (int depth = 0; end < t.size() && !(depth == 0 && (t[end] == ';' || (depth == 0 && t[end] == '}'))); ++end) {
        if (t[end] == '(' || t[end] == '{' || t[end] == '[') ++depth;
        else if (t[end] == ')' || t[end] == '}' || t[end] == ']') --depth;
    }
    return Trim(t, {from, end});
}

Range Element(const std::string& t, Range value, const Literal& l) {
    for (;;) {
        value = Trim(t, value);
        const bool braced = value.end - value.begin >= 2 && t[value.begin] == '{' && MatchingClose(t, value.begin) == value.end - 1;
        const Range outer = value;
        for (const Range part : Split(t, braced ? Range{value.begin + 1, value.end - 1} : value, ","))
            if (part.begin <= l.begin && part.end >= l.end) value = part;
        if (value.begin == outer.begin && value.end == outer.end) return value;
    }
}

void ScanDeclarations(const Source& s, Coverage& c) {
    const std::string& t = s.masked;
    static const std::regex code(R"([a-z0-9_.]+)");
    static const std::regex starts(
        R"((?:\breturn\b|\b(?:view|c|prompt|card)\.\w+\s*=|(?:constexpr|const)\s+(?:const\s+)?char\s*\*?\s*(?:const\s+)?k\w*(?:Help|Text|Note|Prompt|Message)\s*(?:\[\])?\s*=|PlayCheck\{\s*false\s*,))");
    std::vector<Range> values;
    for (auto m = std::sregex_iterator(t.begin(), t.end(), starts); m != std::sregex_iterator(); ++m) {
        const size_t from = size_t(m->position() + m->length());
        values.push_back(ValueEnd(t, from));
    }
    for (const Literal& l : s.literals) {
        if (!HasWord(l.text) || std::regex_match(l.text, code)) continue;
        for (const Range value : values) {
            if (value.begin > l.begin || value.end < l.end) continue;
            const Range element = Element(t, value, l);
            const Range branch = Trim(t, element);
            for (std::string& text : Templates(s, branch))
                if (!std::regex_match(text, code)) c.required.push_back({s.name + ":" + std::to_string(s.Line(l.begin)), std::move(text)});
        }
    }
}

// Prose a player reads, wherever the source keeps it: any sentence-like literal that is not on a log or report line.
bool ProseLike(const std::string& text) {
    if (text.size() < 8 || text.find("##") != std::string::npos || text.find('=') != std::string::npos ||
        text.find("http") != std::string::npos || text.find("::") != std::string::npos || text.starts_with("Launcher"))
        return false;
    if (!std::isupper(static_cast<unsigned char>(text[0])) && text[0] != '(') return false;
    size_t words = 0;
    bool in_word = false;
    for (const unsigned char c : text) {
        if (std::isalpha(c)) {
            if (!in_word) ++words;
            in_word = true;
        } else if (c != '\'') {
            in_word = false;
        }
    }
    return words >= 2 && text.find(' ') != std::string::npos && text.back() != ' ' && text.back() != '(';
}

// A literal joined to another by '+' is a piece of a longer text, checked through the view-model samples.
bool Joined(const Source& s, const Literal& l) {
    size_t after = l.end;
    while (after < s.masked.size() && std::isspace(static_cast<unsigned char>(s.masked[after]))) ++after;
    size_t before = l.begin;
    while (before > 0 && std::isspace(static_cast<unsigned char>(s.masked[before - 1]))) --before;
    return (after < s.masked.size() && s.masked[after] == '+') || (before > 0 && s.masked[before - 1] == '+');
}

void ScanProse(const Source& s, Coverage& c) {
    static const char* const logs[] = {"printf", "puts(", "Log(", "LogSafe", "cerr", "details", "StartupReached", "CHECK(",
                                       "push_back(\"", "lines.", "out +=", "text +="};
    for (const Literal& l : s.literals) {
        if (!ProseLike(l.text) || Joined(s, l)) continue;
        const size_t from = s.masked.rfind('\n', l.begin) + 1;
        const size_t to = s.masked.find('\n', l.end);
        const std::string line = s.masked.substr(from, to - from);
        const bool logged = std::any_of(std::begin(logs), std::end(logs), [&](const char* m) { return line.find(m) != std::string::npos; });
        if (!logged) c.required.push_back({s.name + ":" + std::to_string(s.Line(l.begin)), l.text});
    }
}

// Text nobody reads as a sentence, or that keeps its original spelling in every language.
bool Intentional(std::string_view text) {
    static const std::set<std::string_view> kept = {
        "Catherine: Full Body PC", "Vulkan", "Windows x64", "Linux x86-64", "Linux (%s)", "Windows", "Linux", "FSR 1",
        "SMAA", "VSync", "Xbox", "PlayStation", "DualShock", "DualSense", "Xbox 360", "Xbox One", "PlayStation 3",
        "PlayStation 4", "PlayStation 5", "Nintendo Switch Pro", "Nintendo Joy-Con", "PS4 packages (*.pkg)", "GitHub", "shadPS4", "shadPS4 (Flatpak)",
        "L1", "R1", "L2", "R2", "Options", "PS4 %s", "different version", "read error", "BY SAULOB", "CATHERINE: FULL BODY",
        "LB", "RB", "LT", "RT", "Enter", "Generic PnP Monitor", "Display %s%s", "%s (build %s)", "Online session: ",
        "Log after privacy filtering", "Log shortened to fit", "Log file", "Game version", "Operating system",
        "%s[... %s bytes of the middle of this log were not read for the report ...]\n%s",
        "[... %s%s left out here to fit the report ...]", "launcher failed at %s", "launcher stopped after %s",
        "it is incomplete", "it is damaged", "it holds private details", "TIMING VALIDATION", "Capture usable",
        "PUZZLE CAPTURE: saved beside this log", "60 FPS", "90 FPS", "120 FPS", "144 FPS", "165 FPS", "240 FPS"};
    // Developer-facing text (the report package, the log) and text already in Portuguese.
    static const char* const prefixes[] = {"Launcher", "Testado", "Atualizado", "PC PORT"};
    for (const char* prefix : prefixes)
        if (text.starts_with(prefix)) return true;
    return kept.contains(text);
}

} // namespace audit

void TestUiTextCoverage() {
    using namespace cfb;
    const std::filesystem::path root = CFB_SOURCE_DIR;
    const std::filesystem::path trg = CFB_TRG_SOURCE;
    // The files whose text a player reads: the launcher's pages and views, the in-game online and loading overlays.
    // These files hold both what a player reads and what a report or the log says in English for the developer: the first
    // is checked through the view-model samples, the second is not interface text.
    const char* const developer_files[] = {"launcher/session_diagnostics.cpp", "launcher/crash_session.cpp"};
    const char* const ui_files[] = {
        "launcher/launcher.cpp", "launcher/launcher_pages.cpp", "launcher/controller_assignment.cpp", "launcher/online_page.cpp", "launcher/online_view.cpp",
        "launcher/trophy_page.cpp", "launcher/bug_report_page.cpp", "launcher/problem_dialog.cpp",
        "launcher/package_browser.cpp", "launcher/install_source.cpp", "launcher/file_browser.cpp", "launcher/game_install.cpp", "launcher/game_files.cpp",
        "launcher/incident_report.cpp", "launcher/report_history.cpp", "launcher/options.cpp", "launcher/crash_session.cpp",
        "launcher/session_diagnostics.cpp", "launcher/online_client.cpp", "launcher/graphics_cards.h", "src/net/connection_test.cpp",
        "src/online_menu.h", "src/runtime_online_menu.cpp", "gpu/shim/cfb_overlay.cpp"};
    audit::Coverage coverage;
    for (const char* file : ui_files) {
        const std::optional<audit::Source> s = audit::Load(root / file, file);
        CHECK(s.has_value());
        if (!s) continue;
        audit::ScanCalls(*s, false, coverage);
        audit::ScanDeclarations(*s, coverage);
        if (std::none_of(std::begin(developer_files), std::end(developer_files), [&](const char* f) { return s->name == f; }))
            audit::ScanProse(*s, coverage);
    }
    // The shared TRG launcher component: its own rows, buttons and messages.
    for (const char* file : {"src/launcher.cpp", "include/trg/launcher.h"}) {
        const std::optional<audit::Source> s = audit::Load(trg / file, std::string("trg/") + file);
        CHECK(s.has_value());
        if (s) audit::ScanCalls(*s, true, coverage);
    }
    for (const char* shared : {"Off", "On", "Confirm", "Cancel", "Back", "At startup", "Show this launcher", "PLAY", "Quit", "Save",
                               "UNLOCKED", "%d / %d unlocked", "%d / %d unlocked     %d / %d G", "(none)"})
        coverage.required.push_back({"trg defaults", shared});
    // Labels that come from the settings tables rather than from a literal at the call.
    for (const frame_rate::Choice& choice : frame_rate::kChoices) coverage.required.push_back({"frame rate", choice.label});
    coverage.required.push_back({"frame rate", frame_rate::kHelp});
    coverage.required.push_back({"frame rate", frame_rate::kOnlineRequires30});
    for (const CfbResolution& resolution : cfb_resolutions) coverage.required.push_back({"render resolution", resolution.name});
    for (int action = 0; action < CFB_PAD_COUNT; ++action) coverage.required.push_back({"pad bindings", cfb_pad_actions[action].label});
    for (PageId page : kPageOrder) coverage.required.push_back({"pages", PageName(page)});
    for (int request = CFB_PAD_REQUEST_DISABLED; request <= CFB_LOCAL_PLAYERS; ++request) coverage.required.push_back({"controller assignment", cfb_pad_request_label(request)});
    for (int player = 0; player < CFB_KEYBOARD_PLAYER_COUNT; ++player)
        coverage.required.push_back({"keyboard player", cfb_keyboard_player_label(player)});

    std::set<std::string> english;
    for (const localization::UiTextRow& row : localization::PortugueseBrazilUiText().rows) {
        english.insert(row.english);
        std::string plain = row.english;
        for (size_t at = plain.find("%t"); at != std::string::npos; at = plain.find("%t", at)) plain[at + 1] = 's';
        english.insert(plain);
    }
    std::set<std::string> missing;
    for (const audit::Finding& f : coverage.required) {
        if (english.contains(f.text) || audit::Intentional(f.text)) continue;
        if (missing.insert(f.text).second) std::cerr << "untranslated UI text (" << f.where << "): " << f.text << "\n";
    }
    for (const audit::Finding& f : coverage.bypass) std::cerr << "UI text drawn without the translator (" << f.where << "): " << f.text << "\n";
    CHECK(missing.empty());
    CHECK(coverage.bypass.empty());
    CHECK(coverage.required.size() > 300);

    // Each row keeps the English row's placeholders, is Portuguese, and follows the glossary.
    static const std::regex placeholder(R"(%t|%(?:[0-9]+\$)?[-+0 #']*(?:\*|[0-9]+)?(?:\.(?:\*|[0-9]+))?[hlLzjt]*[diuoxXfFeEgGaAcspn%])");
    static const std::regex banned(R"(\bpuzle\b|\b[12]J\b|\bJ[12]\b|\b[12]P\b|\bP[12]\b|Partida Ranqueada|Partida Casual|Partida com Amigo)");
    static const std::set<std::string_view> same = {
        "Online", "Offline", "OK", "Lobby", "Touchpad", "VSync", "Status", "Menu", "Online, em uma sala", "Monitor", "Upscaling", "Letterbox", "480p (854x480)",
        "720p (1280x720)", "1440p (2560x1440)", "1800p (3200x1800)", "4K (3840x2160)", "Jogando - Babel", "%s    Offline",
        "%s    Playing - Babel"};
    for (const localization::UiTextRow& row : localization::PortugueseBrazilUiText().rows) {
        const auto list = [](const std::string& s) {
            std::vector<std::string> found;
            for (auto m = std::sregex_iterator(s.begin(), s.end(), placeholder); m != std::sregex_iterator(); ++m) found.push_back(m->str());
            return found;
        };
        if (list(row.english) != list(row.text)) std::cerr << "placeholders differ: " << row.english << "\n";
        CHECK(list(row.english) == list(row.text));
        if (std::regex_search(row.text, banned)) std::cerr << "outside the glossary: " << row.text << "\n";
        CHECK(!std::regex_search(row.text, banned));
        if (row.english == row.text && !same.contains(row.english)) std::cerr << "left in English: " << row.english << "\n";
        CHECK(row.english != row.text || same.contains(row.english));
    }
}

// The text the launcher's models and view helpers produce in every state, after the Portuguese translation.
void TestViewModelTranslation() {
    using namespace cfb;
    localization::SetActiveLanguage("english");
    const std::vector<view_audit::Sample> english = view_audit::Collect();
    CHECK(english.size() > 60);
    localization::SetActiveLanguage("pt-BR");
    const std::vector<view_audit::Sample> portuguese = view_audit::Collect();
    CHECK(portuguese.size() == english.size());
    std::set<std::string> reported;
    for (const view_audit::Sample& sample : portuguese) {
        const std::vector<std::string> left = view_audit::EnglishWordsIn(sample.text);
        if (left.empty() || !reported.insert(sample.text).second) continue;
        std::cerr << "English left in " << sample.where << ": " << sample.text << "  [" << left.front() << "]\n";
        CHECK(left.empty());
    }
    // The singular and the plural, and the date.
    CHECK(TestedAgoText(60) == "Testado h\xC3\xA1 1 minuto" && TestedAgoText(120) == "Testado h\xC3\xA1 2 minutos");
    CHECK(TestedAgoText(3600) == "Testado h\xC3\xA1 1 hora" && TestedAgoText(7200) == "Testado h\xC3\xA1 2 horas");
    CHECK(TestedAgoText(3 * 86400) == "Testado h\xC3\xA1 3 dias" && TestedAgoText(10) == "Testado agora mesmo");
    CHECK(LobbyUpdatedText(1) == "Atualizado h\xC3\xA1 1 minuto" && LobbyUpdatedText(5) == "Atualizado h\xC3\xA1 5 minutos");
    std::tm local{};
    local.tm_year = 2026 - 1900;
    local.tm_mon = 11;
    local.tm_mday = 1;
    local.tm_hour = 23;
    local.tm_min = 4;
    local.tm_isdst = -1;
    const std::time_t when = std::mktime(&local);
    CHECK(LogDateText(when) == "01/12/2026 23:04");
    CHECK(LogDateText(when, false) == "Dec 1, 2026 23:04");
    local.tm_mon = 10;
    local.tm_mday = 27;
    local.tm_hour = 14;
    local.tm_min = 39;
    CHECK(LogDateText(std::mktime(&local)) == "27/11/2026 14:39");
    localization::SetActiveLanguage("english");
    CHECK(TestedAgoText(3 * 86400) == "Tested 3 days ago" && LogDateText(when) == "Dec 1, 2026 23:04");
}

void TestTitleMenuPtBrGuards() {
    char err[256] = {};
    uint8_t small[64] = {};
    CHECK(cfb_title_menu_ptbr_apply(nullptr, 0, "CUSA14836-1.00", err, sizeof(err)) == 0);
    CHECK(cfb_title_menu_ptbr_apply(small, sizeof(small), "CUSA99999-1.00", err, sizeof(err)) == 0);
    CHECK(cfb_title_menu_ptbr_apply(small, sizeof(small), "CUSA14836-1.00", err, sizeof(err)) == 0);
}

void TestBinaryRebuilds() {
    using namespace cfb::localization;
    const TranslationCatalog embedded = ParseCatalog(EmbeddedPtBrSheets());
    CHECK(embedded.errors.empty());
    CHECK(embedded.entries.size() >= 80);
    for (const TranslationEntry& e : embedded.entries) {
        CHECK(ValidUtf8AndNoMojibake(e.pt_br));
    }

    // Synthetic BMD with Portuguese accents + long string + control code preservation
    const cfb::prompts::Bytes bmd = MakeSyntheticBmd("MSG_000", "Hello world");
    const std::string src = "{D841}Hello world";
    const std::string pt =
        "{D841}Ol\xC3\xA1, a\xC3\xA7\xC3\xBA" "car, cora\xC3\xA7\xC3\xA3" "o, p\xC3\xAA" "ssego, \xC3\xB4" "nibus, "
        "\xC3\x81\xC3\x80\xC3\x82\xC3\x83\xC3\x89\xC3\x8A\xC3\x8D\xC3\x93\xC3\x94\xC3\x95\xC3\x9A\xC3\x87 "
        "com texto bem mais longo que o original para testar realoca\xC3\xA7\xC3\xA3" "o completa.";
    TranslationEntry entry{"id0", "data/Base.cpk", "test.bmd", "", "msg:0:MSG_000:p0", Sha256Hex(src), pt};
    std::unordered_map<std::string, const TranslationEntry*> slots{{"msg:0:MSG_000:p0", &entry}};

    size_t tr = 0, fb = 0, mm = 0;
    std::string err;
    const auto rebuilt = ApplyBmdTranslations(bmd, slots, &tr, &fb, &mm, &err);
    CHECK(rebuilt.has_value());
    CHECK(tr == 1 && fb == 0 && mm == 0);

    // SHA-256 mismatch safely falls back to English
    TranslationEntry bad_entry = entry;
    bad_entry.source_sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
    slots["msg:0:MSG_000:p0"] = &bad_entry;
    tr = fb = mm = 0;
    const auto fallback_bmd = ApplyBmdTranslations(bmd, slots, &tr, &fb, &mm, &err);
    CHECK(fallback_bmd.has_value());
    CHECK(tr == 0 && mm == 1);

    // NetworkMessage.bin round-trip + translation
    const auto net_bin = MakeSyntheticNetworkBin({{0, "System error."}, {1, "Cancel?"}});
    TranslationEntry net_tr{"id1", "data/Base.cpk", "network/NetworkMessage.bin", "", "net:0",
                            Sha256Hex("System error."), "Erro do sistema."};
    std::unordered_map<std::string, const TranslationEntry*> net_slots{{"net:0", &net_tr}};
    tr = fb = mm = 0;
    const auto rebuilt_net = ApplyNetworkMessageTranslations(net_bin, net_slots, &tr, &fb, &mm, &err);
    CHECK(rebuilt_net.has_value());
    CHECK(tr == 1 && fb == 1 && mm == 0);

    // MailData.DAT translation + overflow rejection
    const auto mail_dat = MakeSyntheticMailDat("KRIOS", "Hello");
    TranslationEntry mail_ok{"id2", "data/Base.cpk", "cellphone/mail/MailData.DAT", "", "mail:0:subject",
                             Sha256Hex("Hello"), "Ol\xC3\xA1!"};
    std::unordered_map<std::string, const TranslationEntry*> mail_slots{{"mail:0:subject", &mail_ok}};
    tr = fb = mm = 0;
    const auto rebuilt_mail = ApplyMailDataTranslations(mail_dat, mail_slots, &tr, &fb, &mm, &err);
    CHECK(rebuilt_mail.has_value());
    CHECK(tr == 1 && fb == 1 && mm == 0);

    TranslationEntry mail_overflow{"id3", "data/Base.cpk", "cellphone/mail/MailData.DAT", "", "mail:0:sender",
                                   Sha256Hex("KRIOS"), "Nome extremamente longo que excede quarenta bytes"};
    std::unordered_map<std::string, const TranslationEntry*> bad_mail{{"mail:0:sender", &mail_overflow}};
    const auto overflow_res = ApplyMailDataTranslations(mail_dat, bad_mail, &tr, &fb, &mm, &err);
    CHECK(!overflow_res.has_value());
}

// The Config crash: a message page is lines ending with the {D821} the game's reader stops at. A rebuild that keeps only
// the first line lets the reader run on into the next entry's header.
void TestPageEndsAreKept() {
    using namespace cfb::localization;
    namespace nt = native_text;
    const cfb::prompts::Bytes original = MakeSyntheticBmd("MSG_000", "Hello world", "William Blake");
    CHECK(nt::ParseBmd(original).error.empty());
    CHECK(nt::ParseBmd(original).walks.size() == 1 && nt::ParseBmd(original).walks[0].ended &&
          nt::ParseBmd(original).walks[0].nuls == 2);

    const std::string first = "{D841}Hello world", second = "William Blake";
    const std::string pt_first = "{D841}Ol\xC3\xA1, mundo, com um texto bem mais longo que o original.", pt_second = "Guilherme Blake";
    TranslationEntry line0{"a", "data/Base.cpk", "t.bmd", "", "msg:0:MSG_000:p0", Sha256Hex(first), pt_first};
    TranslationEntry line1{"b", "data/Base.cpk", "t.bmd", "", "msg:0:MSG_000:p0:l1", Sha256Hex(second), pt_second};
    std::string err;
    size_t tr = 0, fb = 0, mm = 0;
    const auto first_only = ApplyBmdTranslations(original, {{"msg:0:MSG_000:p0", &line0}}, &tr, &fb, &mm, &err);
    CHECK(first_only.has_value());
    CHECK(tr == 1 && fb == 1 && mm == 0); // the author line is counted, and kept as it was
    if (first_only) {
        CHECK(nt::CompareBmd(original, *first_only).empty());
        const nt::BmdModel model = nt::ParseBmd(*first_only);
        CHECK(model.error.empty() && model.walks.size() == 1 && model.walks[0].ended && model.walks[0].nuls == 2);
        std::vector<uint8_t> kept;
        for (const char c : second) {
            kept.push_back(uint8_t(c));
            kept.push_back(0);
        }
        CHECK(std::search(first_only->begin(), first_only->end(), kept.begin(), kept.end()) != first_only->end());
    }
    tr = fb = mm = 0;
    const auto both = ApplyBmdTranslations(original, {{"msg:0:MSG_000:p0", &line0}, {"msg:0:MSG_000:p0:l1", &line1}}, &tr, &fb,
                                           &mm, &err);
    CHECK(both.has_value() && tr == 2 && fb == 0 && mm == 0);
    if (both) CHECK(nt::CompareBmd(original, *both).empty());

    // What the old rebuild wrote (first line only, no {D821}) is rejected by the check.
    cfb::prompts::Bytes legacy = original;
    const std::vector<uint8_t> tail = {0x00, 0x00, 0x21, 0xD8, 0x00, 0x00};
    const auto cut = std::search(legacy.begin(), legacy.end(), tail.begin(), tail.end());
    CHECK(cut != legacy.end());
    if (cut != legacy.end()) {
        std::fill(cut + 2, cut + 4, uint8_t(0));
        CHECK(!nt::CompareBmd(original, legacy).empty());
    }
}

// A selection as the game's compiler wrote story_06's MSG_YESNO: the second option's pointer is one byte early, inside
// the NUL that ends the first. Translating the first option must keep the second as the text the game shows.
cfb::prompts::Bytes MakeSyntheticYesNo() {
    cfb::prompts::Bytes buf(0x2C, 0);
    const size_t entry_pos = buf.size();
    PushLe32(buf, 1); // selection
    const size_t npos = buf.size();
    buf.resize(npos + 32, 0);
    std::memcpy(buf.data() + npos, "MSG_YESNO", 9);
    PushLe16(buf, 2);
    PushLe16(buf, 0xFFFF);
    const size_t ptr_pos = buf.size();
    PushLe32(buf, 0);
    PushLe32(buf, 0);
    const size_t size_pos = buf.size();
    PushLe32(buf, 0);
    const size_t yes = buf.size();
    for (const uint16_t u : {uint16_t(0xD841), uint16_t('Y'), uint16_t('e'), uint16_t('s'), uint16_t(0)}) PushLe16(buf, u);
    const size_t no = buf.size();
    for (const uint16_t u : {uint16_t(0xD841), uint16_t('N'), uint16_t('o'), uint16_t(0)}) PushLe16(buf, u);
    PutLe32(buf, size_pos, uint32_t(buf.size() - yes));
    while (buf.size() & 3) buf.push_back(0);
    const size_t rel_off = buf.size();
    const uint8_t relocs[5] = {0x00, 0x04, 0x04, uint8_t((ptr_pos - 0x18 - 0x10) >> 1), 0x02};
    buf.insert(buf.end(), relocs, relocs + 5);
    while (buf.size() & 3) buf.push_back(0);
    PutLe32(buf, 0x00, 0x12345678u);
    PutLe32(buf, 0x04, 0x00010000u);
    PutLe32(buf, 0x0C, uint32_t(buf.size()));
    PutLe32(buf, 0x10, uint32_t(rel_off));
    PutLe32(buf, 0x14, uint32_t(buf.size() - rel_off));
    PutLe32(buf, 0x18, 0x10);
    PutLe32(buf, 0x1C, 1);
    PutLe32(buf, 0x20, uint32_t(rel_off - 0x18));
    PutLe32(buf, 0x24, 0);
    PutLe32(buf, 0x28, uint32_t(entry_pos - 0x18));
    PutLe32(buf, ptr_pos, uint32_t(yes - 0x18));
    PutLe32(buf, ptr_pos + 4, uint32_t(no - 1 - 0x18));
    return buf;
}

void TestOddSelectionPointers() {
    using namespace cfb::localization;
    namespace nt = native_text;
    const cfb::prompts::Bytes original = MakeSyntheticYesNo();
    TranslationEntry yes{"y", "data/Base.cpk", "t.bf", "", "msg:0:MSG_YESNO:p0", Sha256Hex("{D841}Yes"), "{D841}Sim"};
    std::string err;
    size_t tr = 0, fb = 0, mm = 0;
    const auto rebuilt = ApplyBmdTranslations(original, {{"msg:0:MSG_YESNO:p0", &yes}}, &tr, &fb, &mm, &err);
    CHECK(rebuilt.has_value() && tr == 1 && mm == 0);
    if (!rebuilt) return;
    CHECK(nt::CompareBmd(original, *rebuilt).empty());
    const size_t entry = 0x18 + (size_t((*rebuilt)[0x28]) | size_t((*rebuilt)[0x29]) << 8);
    const size_t second = 0x18 + (size_t((*rebuilt)[entry + 44]) | size_t((*rebuilt)[entry + 45]) << 8);
    const std::vector<uint8_t> no = {0x41, 0xD8, 'N', 0, 'o', 0, 0, 0};
    CHECK(second % 2 == 0 && second + no.size() <= rebuilt->size() &&
          std::equal(no.begin(), no.end(), rebuilt->begin() + std::ptrdiff_t(second)));
}

// A straight-alpha RGBA image as an uncompressed-filter PNG, for looking at generated artwork.
void WritePng(const std::filesystem::path& path, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    std::vector<uint8_t> raw;
    for (uint32_t y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba.begin() + std::ptrdiff_t(size_t(y) * w * 4), rgba.begin() + std::ptrdiff_t(size_t(y + 1) * w * 4));
    }
    uLongf packed_size = compressBound(uLong(raw.size()));
    std::vector<uint8_t> packed(packed_size);
    compress2(packed.data(), &packed_size, raw.data(), uLong(raw.size()), 9);
    packed.resize(packed_size);
    std::ofstream out(path, std::ios::binary);
    const auto be32 = [&](uint32_t v) { const char b[4] = {char(v >> 24), char(v >> 16), char(v >> 8), char(v)}; out.write(b, 4); };
    const auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        be32(uint32_t(data.size()));
        std::vector<uint8_t> typed(type, type + 4);
        typed.insert(typed.end(), data.begin(), data.end());
        out.write(reinterpret_cast<const char*>(typed.data()), std::streamsize(typed.size()));
        be32(uint32_t(crc32(0, typed.data(), uInt(typed.size()))));
    };
    out.write("\x89PNG\r\n\x1a\n", 8);
    std::vector<uint8_t> ihdr = {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w), uint8_t(h >> 24),
                                 uint8_t(h >> 16), uint8_t(h >> 8), uint8_t(h), 8, 6, 0, 0, 0};
    chunk("IHDR", ihdr);
    chunk("IDAT", packed);
    chunk("IEND", {});
}

// The title screen the player sees (field/obj/m091_008.GMD, pressanybutton.dds), in Portuguese, from the real archive.
void TestTitleScreenIfPresent() {
    const char* root = std::getenv("CFB_GAME_ROOT");
    if (!root || !*root) {
        std::printf("SKIPPED: the real title screen (CFB_GAME_ROOT not set)\n");
        return;
    }
    const std::filesystem::path app0 = cfb::PathFromUtf8(root);
    cfb::prompts::CpkArchive model;
    std::string why;
    const bool opened = model.Open(app0 / "data" / "Model.cpk", &why);
    CHECK(opened);
    if (!opened) return;
    namespace ts = cfb::title_screen;
    std::vector<std::pair<char, ts::Texture>> textures;
    std::optional<cfb::prompts::Bytes> english;
    for (const ts::Entry& entry : ts::Entries()) {
        const cfb::prompts::CpkEntry* found = model.Find(entry.path);
        CHECK(found != nullptr);
        if (!found) return;
        std::optional<cfb::prompts::Bytes> data = model.Read(*found, 16u << 20, &why);
        CHECK(data && data->size() == entry.size && cfb::prompts::Crc32(*data) == entry.crc);
        if (!data) return;
        std::optional<ts::Texture> texture = ts::DecodeTexture(*data, &why);
        CHECK(texture.has_value());
        if (!texture) return;
        textures.emplace_back(entry.language, std::move(*texture));
        if (entry.language == 0) english = std::move(data);
    }
    const auto of = [&](char language) -> const ts::Texture* {
        for (const auto& [letter, texture] : textures)
            if (letter == language) return &texture;
        return nullptr;
    };
    const std::optional<ts::Texture> pt = ts::ComposePortuguese(of, &why);
    CHECK(pt.has_value());
    if (!pt) {
        std::cerr << "title screen: " << why << "\n";
        return;
    }
    CHECK(pt->size() == size_t(ts::kWidth) * ts::kHeight * 4);
    // Handwriting from the original's left edge to the copyright line's start; the copyright line ends where the
    // original ones do; the two never touch.
    int hand_left = 9999, hand_right = -1, copy_left = 9999, copy_right = -1, ink = 0;
    for (uint32_t y = 0; y < ts::kHeight; ++y) {
        for (uint32_t x = 0; x < ts::kWidth; ++x) {
            if ((*pt)[(size_t(y) * ts::kWidth + x) * 4 + 3] <= 8) continue;
            ++ink;
            if (y < 88) {
                hand_left = std::min(hand_left, int(x));
                hand_right = std::max(hand_right, int(x));
            } else if (x > 455) {
                copy_left = std::min(copy_left, int(x));
                copy_right = std::max(copy_right, int(x));
            }
        }
    }
    CHECK(ink > 20000);
    CHECK(hand_left >= 9 && hand_left <= 24 && hand_right <= 730);
    CHECK(copy_right == 1011 && copy_left > 455);
    const ts::Texture& es = textures[1].second;
    CHECK(textures[1].first == 'S');
    CHECK(*pt != es && *pt != textures[0].second);

    std::optional<cfb::prompts::Bytes> painted = ts::Paint(*english, *pt, &why);
    CHECK(painted.has_value() && painted->size() == english->size());
    if (!painted) return;
    // Everything outside the texture's own blocks stays as it was.
    size_t changed_outside = 0, first = painted->size(), last = 0;
    for (size_t i = 0; i < painted->size(); ++i)
        if ((*painted)[i] != (*english)[i]) {
            first = std::min(first, i);
            last = std::max(last, i);
        }
    CHECK(last - first < size_t(ts::kWidth) * ts::kHeight * 4 / 3); // the texture and its mip levels, nothing else
    for (size_t i = 0; i < 0x40; ++i) changed_outside += (*painted)[i] != (*english)[i];
    CHECK(changed_outside == 0);
    const std::optional<ts::Texture> back = ts::DecodeTexture(*painted, &why);
    CHECK(back.has_value());
    if (!back) return;
    double alpha_error = 0;
    for (size_t i = 3; i < back->size(); i += 4) alpha_error += std::abs(int((*back)[i]) - int((*pt)[i]));
    CHECK(alpha_error / double(ts::kWidth * ts::kHeight) < 3.0);
    CHECK(!ts::Paint(es, *pt, &why).has_value());

    // The Exit Game overlay of Model.cpk carries the Portuguese title screen beside the menu, and Model.cpk's pt-BR
    // artwork recipes; other languages don't.
    const auto pt_install = cfb::exit_game::BuildInstallation(app0, 'P', &why);
    const auto art_targets = cfb::artwork::Targets(cfb::artwork::PtBrPlan());
    const auto model_art = art_targets.find(cfb::artwork::kModelArchive);
    const size_t model_entries = model_art == art_targets.end() ? 0 : model_art->second.size();
    CHECK(pt_install && pt_install->entries == 2 + model_entries && pt_install->archives.size() == 1);
    const auto en_install = cfb::exit_game::BuildInstallation(app0, 0, &why);
    CHECK(en_install && en_install->entries == 1);

    // The resource the game reads: the title object in the production-built overlay, every mip level. The prompt is drawn
    // smaller than its texture, so the lower levels are what the player sees.
    const cfb::prompts::Bytes* built_title = nullptr;
    if (pt_install) {
        for (const cfb::prompts::FilePatch& patch : pt_install->archives.front().overlay.patches)
            if (patch.label == ts::Entries().front().path) built_title = &patch.data;
    }
    CHECK(built_title != nullptr);
    std::vector<ts::Texture> built_levels;
    if (built_title) {
        CHECK(ts::MipLevels(*built_title) == 3 && ts::MipLevels(*english) == 3);
        ts::Texture expected = *pt;
        uint32_t w = ts::kWidth, h = ts::kHeight;
        for (uint32_t level = 0; level < 3; ++level, w /= 2, h /= 2) {
            const std::optional<ts::Texture> got = ts::DecodeTexture(*built_title, &why, level);
            const std::optional<ts::Texture> was = ts::DecodeTexture(*english, &why, level);
            CHECK(got.has_value() && was.has_value());
            if (!got || !was) break;
            double near = 0, far = 0;
            for (size_t i = 3; i < got->size(); i += 4) {
                near += std::abs(int((*got)[i]) - int(expected[i]));
                far += std::abs(int((*got)[i]) - int((*was)[i]));
            }
            const double pixels = double(w) * h;
            if (near / pixels >= 4.0 || far / pixels <= 4.0)
                std::cerr << "title level " << level << ": " << near / pixels << " from the Portuguese, " << far / pixels
                          << " from the English\n";
            CHECK(near / pixels < 4.0); // the level is the Portuguese art, halved level by level
            CHECK(far / pixels > 4.0);  // and not the English art any more
            built_levels.push_back(*got);
            if (level < 2) expected = ts::Halve(expected, w, h);
        }
        // The copyright line (the lower rows) is the same text in every level, so the earlier fix stays.
        const std::optional<ts::Texture> first = ts::DecodeTexture(*built_title, &why, 0);
        CHECK(first.has_value() && *first != textures[0].second);
    }

    // The piano menu atlas: the Portuguese rows from the five languages' atlases, all 27 rows inked.
    namespace eg = cfb::exit_game;
    std::vector<std::pair<char, eg::Atlas>> atlases;
    std::optional<cfb::prompts::Bytes> menu;
    for (const eg::Entry& entry : eg::Entries()) {
        const cfb::prompts::CpkEntry* found = model.Find(entry.path);
        std::optional<cfb::prompts::Bytes> data = found ? model.Read(*found, 16u << 20, &why) : std::nullopt;
        CHECK(data.has_value());
        if (!data) return;
        std::optional<eg::Atlas> atlas = eg::DecodeMenuAtlas(*data, &why);
        CHECK(atlas.has_value());
        if (!atlas) return;
        atlases.emplace_back(entry.language, std::move(*atlas));
        if (entry.language == 0) menu = std::move(data);
    }
    const std::optional<cfb::prompts::Bytes> pt_menu = eg::PaintPortugueseMenu(
        *menu,
        [&](char language) -> const eg::Atlas* {
            for (const auto& [letter, atlas] : atlases)
                if (letter == language) return &atlas;
            return nullptr;
        },
        &why);
    CHECK(pt_menu.has_value());
    if (!pt_menu) return;
    const std::optional<eg::Atlas> pt_atlas = eg::DecodeMenuAtlas(*pt_menu, &why);
    CHECK(pt_atlas.has_value());
    if (!pt_atlas) return;
    for (uint32_t row = 0; row < 27; ++row) {
        size_t ink = 0;
        for (uint32_t y = row * 150; y < row * 150 + 150 && y < 4096; ++y)
            for (uint32_t x = 0; x < 768; ++x) ink += (*pt_atlas)[(size_t(y) * 1024 + x) * 4 + 3] > 8;
        if (ink < 500) std::cerr << "piano row " << row << " has no lettering\n";
        CHECK(ink >= 500);
    }

    if (const char* preview = std::getenv("CFB_LOCALIZATION_PREVIEW_DIR"); preview && *preview) {
        const std::filesystem::path dir = cfb::PathFromUtf8(preview);
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        WritePng(dir / "title_pressanybutton_ptbr.png", *back, ts::kWidth, ts::kHeight);
        WritePng(dir / "title_pressanybutton_en.png", textures[0].second, ts::kWidth, ts::kHeight);
        for (size_t level = 0; level < built_levels.size(); ++level)
            WritePng(dir / ("title_built_level" + std::to_string(level) + ".png"), built_levels[level], ts::kWidth >> level,
                     ts::kHeight >> level);
        // The menu atlas the game reads: the production overlay's model (exit_game_tests checks it against the keys).
        std::optional<eg::Atlas> built_menu;
        if (pt_install)
            for (const cfb::prompts::FilePatch& patch : pt_install->archives.front().overlay.patches)
                if (patch.label == eg::Entries().front().path) built_menu = eg::DecodeMenuAtlas(patch.data, &why);
        CHECK(built_menu.has_value());
        WritePng(dir / "piano_menu_ptbr.png", built_menu ? *built_menu : *pt_atlas, 1024, 4096);
    }
}

// Every resource the production rebuild replaces, checked against the original it replaces and the game's own readers.
void CheckRebuiltResourceStructure(const std::filesystem::path& app0, const cfb::localization::TranslationInstallation& built) {
    namespace nt = native_text;
    size_t resources = 0, pages = 0;
    const auto artwork = cfb::artwork::Targets(cfb::artwork::PtBrPlan());
    for (const cfb::prompts::ArchiveResult& archive : built.installation.archives) {
        cfb::prompts::CpkArchive cpk;
        std::string why;
        const std::string file = archive.guest.substr(archive.guest.rfind('/') + 1);
        CHECK(cpk.Open(app0 / "data" / file, &why));
        for (const cfb::prompts::FilePatch& patch : archive.overlay.patches) {
            if (patch.label.empty()) continue;
            const cfb::prompts::CpkEntry* entry = cpk.Find(patch.label);
            CHECK(entry != nullptr);
            if (!entry) continue;
            const std::optional<cfb::prompts::Bytes> original = cpk.Read(*entry, 64u << 20, &why);
            CHECK(original.has_value());
            if (!original) continue;
            std::string low = patch.label;
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            if (low.ends_with(".dds") || low.ends_with(".spd") || low.ends_with(".gmd") || low.ends_with(".apk")) continue;
            // A PAC of sprite sheets only the artwork recipes paint (puzzle/panel/panel.pac) holds no text.
            if (const auto it = artwork.find("data/" + file);
                low.ends_with(".pac") && it != artwork.end() && it->second.count(patch.label))
                continue;
            std::string problem;
            if (low.ends_with(".bmd")) problem = nt::CompareBmd(*original, patch.data, &pages);
            else if (low.ends_with(".bf")) problem = nt::CompareBf(*original, patch.data, &pages);
            else if (low.ends_with(".pac")) problem = nt::ComparePac(*original, patch.data, &pages);
            else if (low == "network/networkmessage.bin") problem = nt::CompareNetworkMessages(*original, patch.data);
            else if (low.starts_with("cellphone/mail/maildata")) problem = nt::CompareMailData(*original, patch.data);
            else problem = "no structural check for this resource";
            if (!problem.empty()) std::cerr << "rebuilt " << patch.label << ": " << problem << "\n";
            CHECK(problem.empty());
            ++resources;
        }
    }
    if (resources != built.translated_entries)
        std::cerr << resources << " text resources checked, " << built.translated_entries << " rebuilt\n";
    CHECK(resources == built.translated_entries);
    std::cerr << resources << " rebuilt text resources, " << pages << " pages read as the game reads them\n";
    CHECK(pages > 17000);
}

void TestRealGameIfPresent() {
    const char* root = std::getenv("CFB_GAME_ROOT");
    if (!root || !*root) {
        std::printf("SKIPPED: the real archives (CFB_GAME_ROOT not set)\n");
        return;
    }
    const std::filesystem::path app0 = cfb::PathFromUtf8(root);
    const bool present = std::filesystem::exists(app0 / "data" / "Base.cpk");
    CHECK(present);
    if (!present) return;

    using namespace cfb::localization;
    const TranslationCatalog catalog = ParseCatalog(EmbeddedPtBrSheets());
    CHECK(catalog.errors.empty());

    std::string err;
    const auto pt_only = BuildPtBrInstallation(catalog, app0, nullptr, &err);
    CHECK(pt_only.has_value());
    if (pt_only) {
        CHECK(pt_only->translated_strings == catalog.entries.size());
        CHECK(pt_only->mismatched_strings == 0);
        std::set<std::string> resources;
        for (const TranslationEntry& e : catalog.entries) resources.insert(e.archive + "|" + e.entry);
        CHECK(pt_only->translated_entries == resources.size());
        CHECK(resources.size() >= 60);
        CheckRebuiltResourceStructure(app0, *pt_only);
        if (const char* dump = std::getenv("CFB_LOCALIZATION_DUMP_DIR"); dump && *dump) {
            const std::filesystem::path dir = cfb::PathFromUtf8(dump);
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            for (const cfb::prompts::ArchiveResult& archive : pt_only->installation.archives) {
                for (const cfb::prompts::FilePatch& patch : archive.overlay.patches) {
                    if (patch.label.empty()) continue;
                    std::string name = patch.label;
                    std::replace(name.begin(), name.end(), '/', '~');
                    std::ofstream out(dir / name, std::ios::binary);
                    out.write(reinterpret_cast<const char*>(patch.data.data()), std::streamsize(patch.data.size()));
                }
            }
        }
    }

    const auto xbox_pack = cfb::prompts::ParsePack(cfb::prompts::EmbeddedXboxPack(), &err);
    CHECK(xbox_pack.has_value());
    if (xbox_pack) {
        const auto merged = BuildPtBrInstallation(catalog, app0, &*xbox_pack, &err);
        CHECK(merged.has_value());
        if (merged) {
            CHECK(merged->translated_strings == catalog.entries.size());
            CHECK(merged->mismatched_strings == 0);
            CHECK(merged->installation.archives.size() == 3);
            // One overlay per archive: the Portuguese text and the Xbox prompts replace different entries of it.
            std::set<std::string> text_labels, merged_labels;
            if (pt_only)
                for (const cfb::prompts::ArchiveResult& archive : pt_only->installation.archives)
                    for (const cfb::prompts::FilePatch& patch : archive.overlay.patches)
                        if (!patch.label.empty()) text_labels.insert(archive.guest + "|" + patch.label);
            for (const cfb::prompts::ArchiveResult& archive : merged->installation.archives) {
                size_t tables = 0;
                for (const cfb::prompts::FilePatch& patch : archive.overlay.patches) {
                    if (patch.label.empty()) ++tables;
                    else merged_labels.insert(archive.guest + "|" + patch.label);
                }
                CHECK(tables == 1);
            }
            for (const std::string& label : text_labels) CHECK(merged_labels.contains(label));
            CHECK(merged_labels.size() > text_labels.size());
            CHECK(merged_labels.contains("/app0/data/Base.cpk|config/config_03.spd"));
            // The Config menu's lettering is Portuguese artwork (artwork_text.cpp) in the text overlay too.
            CHECK(text_labels.contains("/app0/data/Base.cpk|config/config_03.spd"));
        }
    }

    const auto exit_pt = cfb::exit_game::BuildInstallation(app0, 'P', &err);
    CHECK(exit_pt.has_value());

    // Verify all 39 embedded eboot.bin title-menu descriptions patch cleanly in memory.
    const std::filesystem::path eboot = app0 / "eboot.bin";
    if (std::filesystem::exists(eboot)) {
        std::ifstream f(eboot, std::ios::binary);
        f.seekg(0x98f7d0);
        std::vector<uint8_t> image(0x98e220u + 7400u, 0);
        f.read(reinterpret_cast<char*>(image.data() + 0x98e220u), 7400);
        CHECK(f.gcount() == 7400);
        char perr[256] = {};
        CHECK(cfb_title_menu_ptbr_apply(image.data(), image.size(), "CUSA14836-1.00", perr, sizeof(perr)) == 39);
        // Second call must reject because magic is unchanged but entries are already patched or still valid UTF-16LE;
        // verify a corrupted magic is rejected without modifying memory.
        image[0x98e220u] ^= 0xFF;
        CHECK(cfb_title_menu_ptbr_apply(image.data(), image.size(), "CUSA14836-1.00", perr, sizeof(perr)) == 0);
    }
}

} // namespace

int main() {
    TestSettingsAndLanguages();
    TestUiTextTable();
    TestUiTextCoverage();
    TestViewModelTranslation();
    TestTitleMenuPtBrGuards();
    TestBinaryRebuilds();
    TestPageEndsAreKept();
    TestOddSelectionPointers();
    TestRealGameIfPresent();
    TestTitleScreenIfPresent();
    if (g_failures) {
        std::cerr << g_failures << " localization test(s) failed.\n";
        return 1;
    }
    std::cout << "All localization tests passed.\n";
    return 0;
}
