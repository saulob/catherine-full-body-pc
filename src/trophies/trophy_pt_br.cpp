#include "trophies/trophy_pt_br.h"

#include <cstdio>
#include <cstdlib>
#include <string>

#include "net/crypto.h"

namespace cfb::trophies {

namespace {

std::string HexSha256(std::string_view text) {
    const net::Digest digest = net::sha256(text.data(), text.size());
    std::string hex;
    char byte[3];
    for (const uint8_t b : digest) {
        std::snprintf(byte, sizeof(byte), "%02x", b);
        hex += byte;
    }
    return hex;
}

} // namespace

size_t ApplyPortugueseTrophyTexts(TrophySet& set, std::string_view table) {
    size_t changed = 0;
    while (!table.empty()) {
        const size_t end = table.find('\n');
        std::string_view line = table.substr(0, end);
        table = end == std::string_view::npos ? std::string_view{} : table.substr(end + 1);
        if (line.empty() || line.front() == '#') continue;
        std::string_view fields[4];
        size_t count = 0;
        while (count < 4) {
            const size_t tab = line.find('\t');
            fields[count++] = line.substr(0, tab);
            if (tab == std::string_view::npos) break;
            line = line.substr(tab + 1);
        }
        if (count != 4 || fields[2].empty() || fields[3].empty()) continue;
        const int id = std::atoi(std::string(fields[0]).c_str());
        for (Trophy& trophy : set.trophies) {
            if (trophy.id != id || HexSha256(trophy.name + "\n" + trophy.detail) != fields[1]) continue;
            trophy.name = fields[2];
            trophy.detail = fields[3];
            ++changed;
        }
    }
    return changed;
}

} // namespace cfb::trophies
