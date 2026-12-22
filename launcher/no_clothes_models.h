// No Clothes character models: builds the title, character select and multiplayer puzzle replacements from the game's
// own files for the supported build. The installed files are only read; the replacements are served through runtime
// file overlays.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "controller_prompts.h"
#include "prompt_archive.h"

namespace cfb::no_clothes {

using Replacement = std::pair<std::string, prompts::Bytes>;

// Appends one replacement for every character model of data/Model.cpk this feature covers. Returns false, with
// `error` set, when Patch.cpk or a required model is missing or unreadable.
bool BuildModelEntries(const std::filesystem::path& app0, const prompts::CpkArchive& model,
                       std::vector<Replacement>& out, std::string* error);

// Base.cpk entries modified by No Clothes (character select APKs, loading model and cellphone APKs).
const std::vector<std::string>& BaseEntryNames();

// Applies the No Clothes edits to one Base.cpk entry's bytes; entries of another kind stay unchanged.
// Returns false, with `error` set, when a targeted archive or asset is malformed or missing.
bool ApplyBaseEntry(const std::filesystem::path& app0, std::string_view entry, prompts::Bytes& data,
                    std::string* error);

// Frees the models ApplyBaseEntry and BuildPatchOverlay keep between calls, once the overlays are built.
void ReleaseCaches();

// Builds the data/Patch.cpk overlay with the nude puzzle models. Returns false, with `error` set, when the archive or
// a required model is missing or unreadable.
bool BuildPatchOverlay(const std::filesystem::path& app0, prompts::ArchiveResult& out, std::string* error);

} // namespace cfb::no_clothes
