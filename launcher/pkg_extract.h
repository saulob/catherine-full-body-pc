// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// Unpacks a PS4 fake package (fPKG) into a game folder: shadPS4's PKG extractor (src/core/file_format/pkg.cpp,
// pfs.h, pkg_type.cpp and src/core/crypto, removed upstream in "code: Remove fpkg code"), with crypto.h (CNG or OpenSSL) in place of
// Crypto++. scripts/pkg_extract.py follows the same code and writes the same files.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cfb {

struct PackageResult {
    enum Code { kOk, kNotPackage, kUnsupported, kIncomplete, kReadFailed, kWriteFailed, kCancelled };
    Code code = kOk;
    std::string detail; // for the log, not the UI
    bool ok() const { return code == kOk; }
};

struct PackageFile {
    std::string path; // '/' separated, relative to the game folder
    uint64_t size = 0;
};

struct PackageEntryInfo {
    uint32_t id = 0;
    std::string name; // the metadata file it is written as, or its number
    uint32_t size = 0;
    bool encrypted = false;
};

class Package {
public:
    Package();
    ~Package();
    Package(const Package&) = delete;
    Package& operator=(const Package&) = delete;

    // The header, the entry table and param.sfo.
    PackageResult Open(const std::filesystem::path& path);
    // The keys and the inner file system's file list. Packages encrypted for a console are kUnsupported.
    PackageResult LoadFiles();
    // The metadata entries into sce_sys, then every file of the package, into `out`. `progress` returns false to
    // cancel.
    PackageResult Extract(const std::filesystem::path& out,
                          const std::function<bool(uint64_t done, uint64_t total)>& progress);

    // After LoadFiles: the inner file system's files, and one file's bytes read without writing anything. A file that
    // is absent or larger than `max_bytes` is kIncomplete; `progress` returns false to cancel.
    std::vector<PackageFile> Files() const;
    PackageResult ReadFile(const std::string& path, uint64_t max_bytes, std::vector<uint8_t>& out,
                           const std::function<bool(uint64_t done, uint64_t total)>& progress = {});
    PackageResult ReadFileRange(const std::string& path, uint64_t offset, uint64_t length, std::vector<uint8_t>& out);

    // After Open: the entry table (package metadata, readable without the image key).
    std::vector<PackageEntryInfo> Entries() const;
    uint64_t file_size() const;

    const std::string& content_id() const;
    const std::string& sfo() const;
    uint64_t total_bytes() const;
    size_t file_count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace cfb
