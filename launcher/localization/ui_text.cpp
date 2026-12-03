#include "localization/ui_text.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "cfb_ui_text.h"
#include "settings.h"
#include "utf8.h"

namespace cfb {
namespace localization {

extern const char kPtBrUiTextTsv[];

namespace {

std::atomic<const TextLanguage*> g_active_language{std::begin(kTextLanguages)};

std::string_view ActiveLanguage() { return g_active_language.load()->key; }

bool DecodeUi(std::string_view escaped, std::string& out) {
    out.clear();
    out.reserve(escaped.size());
    for (size_t i = 0; i < escaped.size(); ++i) {
        if (escaped[i] != '\\') {
            out.push_back(escaped[i]);
            continue;
        }
        if (++i >= escaped.size()) return false;
        switch (escaped[i]) {
        case 'n': out.push_back('\n'); break;
        case 's': out.push_back(' '); break;
        case 't': out.push_back('\t'); break;
        case '\\': out.push_back('\\'); break;
        default: return false;
        }
    }
    return true;
}

} // namespace

void SetActiveLanguage(std::string_view key) {
    const auto language = std::find_if(std::begin(kTextLanguages), std::end(kTextLanguages),
                                       [key](const TextLanguage& item) { return item.key == key; });
    g_active_language = language == std::end(kTextLanguages) ? std::begin(kTextLanguages) : language;
}

bool PortugueseBrazilSelected() { return ActiveLanguage() == kPortugueseBrazilKey; }

UiTextTable ParseUiTextTable(std::string_view tsv) {
    UiTextTable table;
    size_t start = 0;
    uint32_t number = 0;
    while (start < tsv.size()) {
        size_t end = tsv.find('\n', start);
        if (end == std::string_view::npos) end = tsv.size();
        std::string_view line = tsv.substr(start, end - start);
        start = end + 1;
        ++number;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) continue;
        const size_t tab = line.find('\t');
        UiTextRow row;
        if (tab == std::string_view::npos || line.find('\t', tab + 1) != std::string_view::npos ||
            !DecodeUi(line.substr(0, tab), row.english) || !DecodeUi(line.substr(tab + 1), row.text)) {
            table.errors.push_back("row " + std::to_string(number) + ": expected english and text columns");
            continue;
        }
        if (row.english.empty() || row.text.empty()) {
            table.errors.push_back("row " + std::to_string(number) + ": empty english or text");
            continue;
        }
        table.rows.push_back(std::move(row));
    }
    return table;
}

const UiTextTable& PortugueseBrazilUiText() {
    static const UiTextTable table = ParseUiTextTable(kPtBrUiTextTsv);
    return table;
}

} // namespace localization

namespace {

// %s stands for a value shown as it is (a name, a number, a file); %t for a phrase that is translated in turn.
size_t FindMark(std::string_view text, size_t from) {
    for (size_t at = text.find('%', from); at != std::string_view::npos; at = text.find('%', at + 1))
        if (at + 1 < text.size() && (text[at + 1] == 's' || text[at + 1] == 't')) return at;
    return std::string_view::npos;
}

const std::unordered_map<std::string_view, const std::string*>& PortugueseBrazilIndex() {
    static const auto index = [] {
        std::unordered_map<std::string_view, const std::string*> map;
        for (const localization::UiTextRow& row : localization::PortugueseBrazilUiText().rows) {
            map.emplace(row.english, &row.text);
        }
        return map;
    }();
    return index;
}

const char* FindExactText(std::string_view english, std::string_view language) {
    if (language == kPortugueseBrazilKey) {
        const auto& index = PortugueseBrazilIndex();
        const auto found = index.find(english);
        return found == index.end() ? nullptr : found->second->c_str();
    }
    static constexpr std::pair<std::string_view, const char*> invite_friend[] = {
        {"french", "Inviter un ami"},
        {"italian", "Invita un amico"},
        {"german", "Freund einladen"},
        {"spanish", "Invitar a un amigo"},
    };
    if (english == "Invite Friend") {
        for (const auto& [key, label] : invite_friend) {
            if (language == key) return label;
        }
    }
    return nullptr;
}

std::vector<std::string_view> SplitAtValues(std::string_view text, std::string* marks = nullptr) {
    std::vector<std::string_view> parts;
    size_t from = 0;
    for (size_t at = FindMark(text, 0); at != std::string_view::npos; at = FindMark(text, from)) {
        parts.push_back(text.substr(from, at - from));
        if (marks) marks->push_back(text[at + 1]);
        from = at + 2;
    }
    parts.push_back(text.substr(from));
    return parts;
}

struct ValueRow {
    std::vector<std::string_view> english, text;
    std::string marks; // 's' or 't' for each value
    size_t fixed = 0;
};

const std::vector<ValueRow>& PortugueseBrazilValueRows() {
    static const auto rows = [] {
        std::vector<ValueRow> found;
        for (const localization::UiTextRow& row : localization::PortugueseBrazilUiText().rows) {
            ValueRow value;
            value.english = SplitAtValues(row.english, &value.marks);
            value.text = SplitAtValues(row.text);
            if (value.english.size() < 2 || value.english.size() != value.text.size()) continue;
            for (const std::string_view part : value.english) value.fixed += part.size();
            found.push_back(std::move(value));
        }
        std::stable_sort(found.begin(), found.end(),
                         [](const ValueRow& a, const ValueRow& b) { return a.fixed > b.fixed; });
        return found;
    }();
    return rows;
}

bool MatchValues(const ValueRow& row, std::string_view text, std::vector<std::string_view>& values) {
    const std::vector<std::string_view>& parts = row.english;
    if (text.size() < row.fixed + (parts.size() - 1) || !text.starts_with(parts.front()) ||
        !text.ends_with(parts.back())) {
        return false;
    }
    values.clear();
    size_t at = parts.front().size();
    const size_t end = text.size() - parts.back().size();
    for (size_t i = 1; i + 1 < parts.size(); ++i) {
        const size_t found = text.find(parts[i], at + 1);
        if (found == std::string_view::npos || found + parts[i].size() > end) return false;
        values.push_back(text.substr(at, found - at));
        at = found + parts[i].size();
    }
    if (end <= at) return false;
    values.push_back(text.substr(at, end - at));
    return true;
}

std::string TranslateValues(const std::string& english, int depth);

std::string TranslatePhrase(const std::string& english, int depth) {
    const auto& index = PortugueseBrazilIndex();
    if (const auto found = index.find(english); found != index.end()) return *found->second;
    return TranslateValues(english, depth);
}

std::string TranslateValues(const std::string& english, int depth = 0) {
    const std::string_view text = english;
    std::vector<std::string_view> values;
    for (const ValueRow& row : PortugueseBrazilValueRows()) {
        if (!MatchValues(row, text, values)) continue;
        std::string out(row.text.front());
        for (size_t i = 0; i < values.size(); ++i) {
            if (row.marks[i] == 't' && depth < 3) out.append(TranslatePhrase(std::string(values[i]), depth + 1));
            else out.append(values[i]);
            out.append(row.text[i + 1]);
        }
        return out;
    }
    return english;
}

} // namespace

const char* Tr(const char* english) {
    if (english == nullptr) return nullptr;
    if (const char* exact = FindExactText(english, localization::ActiveLanguage())) return exact;
    return english;
}

std::string Tr(const std::string& english) {
    if (const char* exact = FindExactText(english, localization::ActiveLanguage())) return exact;
    return english;
}

std::string TrValue(const std::string& english) {
    const auto language = localization::ActiveLanguage();
    if (const char* exact = FindExactText(english, language)) return exact;
    return language == kPortugueseBrazilKey ? TranslateValues(english) : english;
}

namespace localization {

const char* TranslateLauncherText(const char* english) {
    if (english == nullptr) return nullptr;
    const auto language = ActiveLanguage();
    if (const char* exact = FindExactText(english, language)) return exact;
    if (language != kPortugueseBrazilKey) return english;
    static std::mutex mutex;
    static std::unordered_map<std::string, std::unique_ptr<const std::string>> composed;
    const std::lock_guard<std::mutex> lock(mutex);
    if (const auto found = composed.find(english); found != composed.end()) return found->second->c_str();
    std::string translated = TranslateValues(english);
    if (translated == english) return english;
    auto& slot = composed[english];
    slot = std::make_unique<const std::string>(std::move(translated));
    return slot->c_str();
}

} // namespace localization
} // namespace cfb

extern "C" const char* cfb_ui_text(const char* english) { return cfb::Tr(english); }

extern "C" size_t cfb_ui_text_value(const char* english, char* out, size_t out_size) {
    const std::string text = cfb::TrValue(english ? english : "");
    if (out && out_size) {
        const size_t copied = std::min(text.size(), out_size - 1);
        std::memcpy(out, text.data(), copied);
        out[copied] = '\0';
    }
    return text.size();
}

extern "C" void cfb_ui_text_load_language(const char* settings_file) {
    if (!settings_file || !*settings_file) {
        cfb::localization::SetActiveLanguage(cfb::kDefaultTextLanguage);
        return;
    }
    const cfb::LauncherSettings settings(cfb::PathFromUtf8(settings_file));
    cfb::localization::SetActiveLanguage(settings.Get(cfb::kTextLanguageKey, cfb::kDefaultTextLanguage));
}
