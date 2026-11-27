// Removes what would identify a player or this PC from text that is about to leave it. Everything else stays: game
// identity, executable hashes, module names, RVAs, NIDs, guest addresses and driver versions are what a report is for.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cfb {

// What only this PC knows. A name may be listed twice: logs can hold it in UTF-8 and in the Windows code page.
struct PrivateFacts {
    std::vector<std::string> user_names;
    std::vector<std::string> machine_names;
    std::vector<std::string> profile_folders;
    std::vector<std::string> install_folders;
    std::vector<std::string> secrets; // the private receipts of reports sent from this PC
};

// The running system's facts, `install_folders` and `secrets`.
PrivateFacts GatherPrivateFacts(const std::vector<std::filesystem::path>& install_folders, const std::vector<std::string>& secrets);

// Valid UTF-8 with LF line ends and no other control characters than tabs, whatever `text` held.
std::string ScrubText(std::string_view text, const PrivateFacts& facts);

} // namespace cfb
