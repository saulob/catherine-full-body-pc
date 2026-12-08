#include "package_browser.h"

#include <iterator>
#include <string>
#include <system_error>
#include <utility>

#include "localization/ui_text.h"
#include "utf8.h"

namespace fs = std::filesystem;

namespace cfb {
namespace {

struct Wanted {
    const char* title;
    const char* extensions;
    const char* none_here;
    const char* hint;
};

constexpr Wanted kPackage{"Select your Catherine: Full Body package (.pkg)", ".pkg", "No .pkg files or folders here.",
                          "Choose the .pkg file. Controller: D-pad to move, A to choose, B to cancel."};
constexpr Wanted kTrophyKey{"Select a shadPS4 keys.json or config.toml", ".json;.toml", "No key files or folders here.",
                            "Choose keys.json or config.toml. Controller: D-pad to move, A to choose, B to cancel."};

const Wanted& WantedText(BrowseFor wanted) { return wanted == BrowseFor::kTrophyKey ? kTrophyKey : kPackage; }

} // namespace

void PackageBrowser::Open(const fs::path& program_folder, BrowseFor wanted) {
    wanted_ = wanted;
    places_.clear();
    if (wanted == BrowseFor::kTrophyKey) {
        AddShadPs4Places(places_);
    }
    for (Place& place : StandardPlaces(program_folder)) {
        places_.push_back(std::move(place));
    }
    std::error_code ec;
    show_all_ = false;
    active_ = true;
    popup_open_ = false;
    Go(!folder_.empty() && fs::is_directory(folder_, ec) ? folder_
                                                         : StartingFolder(places_, WantedText(wanted).extensions));
}

void PackageBrowser::Go(const fs::path& folder) {
    std::error_code ec;
    const fs::path resolved = fs::weakly_canonical(folder, ec);
    folder_ = ec ? folder : resolved;
    listing_ = ListFolder(folder_, show_all_ ? "" : WantedText(wanted_).extensions, false);
    focus_list_ = true;
}

std::optional<fs::path> PackageBrowser::Draw(ImFont* font, float font_size, const trg::Theme& theme) {
    if (!active_) {
        return std::nullopt;
    }
    const Wanted& wanted = WantedText(wanted_);
    const char* title = wanted.title;
    if (!popup_open_) {
        ImGui::OpenPopup(title);
        popup_open_ = true;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x * 0.88f, viewport->Size.y * 0.86f), ImGuiCond_Always);
    bool keep = true;
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
    ImGui::PushFont(font, font_size);
    const std::pair<ImGuiCol, ImVec4> colors[] = {
        {ImGuiCol_WindowBg, theme.popup},          {ImGuiCol_PopupBg, theme.popup},
        {ImGuiCol_TitleBg, theme.panel},           {ImGuiCol_TitleBgActive, theme.panel},
        {ImGuiCol_ChildBg, theme.panel},           {ImGuiCol_FrameBg, theme.frame},
        {ImGuiCol_FrameBgHovered, theme.frame_hot}, {ImGuiCol_FrameBgActive, theme.frame_active},
        {ImGuiCol_Button, theme.frame},            {ImGuiCol_ButtonHovered, theme.frame_hot},
        {ImGuiCol_ButtonActive, theme.frame_active}, {ImGuiCol_Header, ImVec4(theme.accent.x, theme.accent.y, theme.accent.z, 0.35f)},
        {ImGuiCol_HeaderHovered, theme.frame_hot}, {ImGuiCol_HeaderActive, theme.frame_active},
        {ImGuiCol_CheckMark, theme.accent},        {ImGuiCol_NavCursor, theme.accent},
        {ImGuiCol_Text, theme.text},               {ImGuiCol_TextDisabled, theme.dim}};
    for (const auto& [slot, color] : colors) {
        ImGui::PushStyleColor(slot, color);
    }
    const int pushed = static_cast<int>(std::size(colors));
    std::optional<fs::path> picked;
    if (!ImGui::BeginPopupModal(title, &keep, kFlags)) {
        active_ = false;
        ImGui::PopStyleColor(pushed);
        ImGui::PopFont();
        return std::nullopt;
    }

    const fs::path parent = folder_.parent_path();
    ImGui::BeginDisabled(parent.empty() || parent == folder_);
    if (ImGui::Button(Tr("Up"))) {
        Go(parent);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Checkbox(Tr("Show all files"), &show_all_)) {
        Go(folder_);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", Verbatim(Utf8(folder_)));

    const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    const float places_width = ImGui::GetContentRegionAvail().x * 0.24f;
    fs::path enter;
    if (ImGui::BeginChild("places", ImVec2(places_width, -footer), ImGuiChildFlags_Borders)) {
        for (size_t i = 0; i < places_.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(Verbatim(places_[i].label), places_[i].path == folder_)) {
                enter = places_[i].path;
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("files", ImVec2(0, -footer), ImGuiChildFlags_Borders)) {
        if (!listing_.readable) {
            ImGui::TextDisabled("%s", Tr("This folder cannot be read."));
        } else if (listing_.entries.empty()) {
            ImGui::TextDisabled("%s", Tr(show_all_ ? "This folder is empty." : wanted.none_here));
        }
        const float right_edge = ImGui::GetContentRegionAvail().x;
        if (!parent.empty() && parent != folder_ && ImGui::Selectable(Tr("../  (parent folder)"))) {
            enter = parent;
        }
        for (size_t i = 0; i < listing_.entries.size(); ++i) {
            const FolderEntry& entry = listing_.entries[i];
            if (focus_list_) {
                ImGui::SetKeyboardFocusHere();
                focus_list_ = false;
            }
            ImGui::PushID(static_cast<int>(i));
            const std::string label = entry.directory ? entry.name + "/" : entry.name;
            if (ImGui::Selectable(Verbatim(label))) {
                if (entry.directory) {
                    enter = folder_ / PathFromUtf8(entry.name);
                } else {
                    picked = folder_ / PathFromUtf8(entry.name);
                }
            }
            if (!entry.directory) {
                const std::string size = FormatSize(entry.size);
                ImGui::SameLine(right_edge - ImGui::CalcTextSize(size.c_str()).x);
                ImGui::TextDisabled("%s", Verbatim(size));
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();

    // Dear ImGui leaves modal windows open on Escape and on the controller's B.
    if (ImGui::Button(Tr("Cancel")) || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
        ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
        keep = false;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", Tr(wanted.hint));

    if (!enter.empty()) {
        Go(enter);
    }
    if (picked || !keep) {
        ImGui::CloseCurrentPopup();
        active_ = false;
    }
    ImGui::EndPopup();
    ImGui::PopStyleColor(pushed);
    ImGui::PopFont();
    return picked;
}

} // namespace cfb
