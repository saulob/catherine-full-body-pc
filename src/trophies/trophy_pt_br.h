#pragma once

#include <string_view>

#include "trophies/trophy_data.h"

namespace cfb::trophies {

// localization/pt-BR/trophies.tsv as built into the program.
std::string_view PortugueseTrophyTable();

// Each trophy's Brazilian Portuguese name and detail, used only while the pack's own English text is the one the row
// was translated from; returns how many trophies changed.
size_t ApplyPortugueseTrophyTexts(TrophySet& set, std::string_view table = PortugueseTrophyTable());

} // namespace cfb::trophies
