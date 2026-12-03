// Launcher and port UI text in Portuguese (Brazil), keyed by the English source string.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace cfb {

const char* Tr(const char* english);
std::string Tr(const std::string& english);
std::string TrValue(const std::string& english);

// Text shown as it is: already translated where it was made, or a name, a path or a number.
inline const char* Verbatim(const char* text) { return text; }
inline const char* Verbatim(const std::string& text) { return text.c_str(); }

namespace localization {

void SetActiveLanguage(std::string_view key);
bool PortugueseBrazilSelected();
const char* TranslateLauncherText(const char* english);

struct UiTextRow {
    std::string english;
    std::string text;
};

struct UiTextTable {
    std::vector<UiTextRow> rows;
    std::vector<std::string> errors;
};

UiTextTable ParseUiTextTable(std::string_view tsv);
const UiTextTable& PortugueseBrazilUiText();

} // namespace localization
} // namespace cfb
