// Runtime Brazilian Portuguese (pt-BR) text localization: rebuilds translated game text containers (BMD, BF, PAC, EX2B,
// MailData.DAT, NetworkMessage.bin) in memory from the player's own CPK archives and serves them via runtime_file_overlay.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "controller_prompts.h"
#include "embedded_file.h"

namespace cfb::localization {

struct TranslationEntry {
    std::string id;
    std::string archive;
    std::string entry;
    std::string member;
    std::string slot;
    std::string source_sha256;
    std::string pt_br;
};

struct TranslationCatalog {
    std::vector<TranslationEntry> entries;
    std::vector<std::string> errors;
};

struct TranslationInstallation {
    prompts::Installation installation;
    size_t translated_entries = 0;
    size_t translated_strings = 0;
    size_t fallback_strings = 0;
    size_t mismatched_strings = 0;
};

// Embedded localization/pt-BR/sheets/*.json files compiled into the binary.
std::span<const EmbeddedFile> EmbeddedPtBrSheets();

// Parses a list of JSON sheet blobs into one catalog, rejecting duplicate IDs and malformed entries.
TranslationCatalog ParseCatalog(std::span<const EmbeddedFile> sheets);

// Lossless text container helpers exposed for unit testing.
std::optional<prompts::Bytes> ApplyBmdTranslations(
    std::span<const uint8_t> raw,
    const std::unordered_map<std::string, const TranslationEntry*>& slots,
    size_t* translated_out, size_t* fallback_out, size_t* mismatched_out, std::string* error);

std::optional<prompts::Bytes> ApplyBfTranslations(
    std::span<const uint8_t> raw,
    const std::unordered_map<std::string, const TranslationEntry*>& slots,
    size_t* translated_out, size_t* fallback_out, size_t* mismatched_out, std::string* error);

std::optional<prompts::Bytes> ApplyEx2bTranslations(
    std::span<const uint8_t> raw,
    const std::unordered_map<std::string, const TranslationEntry*>& slots,
    size_t* translated_out, size_t* fallback_out, size_t* mismatched_out, std::string* error);

std::optional<prompts::Bytes> ApplyNetworkMessageTranslations(
    std::span<const uint8_t> raw,
    const std::unordered_map<std::string, const TranslationEntry*>& slots,
    size_t* translated_out, size_t* fallback_out, size_t* mismatched_out, std::string* error);

std::optional<prompts::Bytes> ApplyMailDataTranslations(
    std::span<const uint8_t> raw,
    const std::unordered_map<std::string, const TranslationEntry*>& slots,
    size_t* translated_out, size_t* fallback_out, size_t* mismatched_out, std::string* error);

// Builds merged in-memory CPK overlays for pt-BR (and optional Xbox controller prompts when `xbox_pack` is non-null).
// With `with_no_clothes`, the Base.cpk character select models get the No Clothes edit in the same overlay.
std::optional<TranslationInstallation> BuildPtBrInstallation(
    const TranslationCatalog& catalog, const std::filesystem::path& app0,
    const prompts::Pack* xbox_pack, std::string* error, bool with_no_clothes = false);

} // namespace cfb::localization
