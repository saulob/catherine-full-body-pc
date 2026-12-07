#include "updater/update_zip.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <miniz.h>
#include "updater/update_paths.h"
#include "updater/version.h"

namespace trg::update {
namespace {

class ZipArchive {
 public:
  ZipArchive() = default;
  ~ZipArchive() {
    if (open_) {
      mz_zip_reader_end(&archive_);
    }
  }
  ZipArchive(const ZipArchive&) = delete;
  ZipArchive& operator=(const ZipArchive&) = delete;

  bool Open(const std::vector<std::uint8_t>& data) {
    open_ = mz_zip_reader_init_mem(&archive_, data.data(), data.size(), 0) != MZ_FALSE;
    return open_;
  }

  mz_zip_archive& get() { return archive_; }

 private:
  mz_zip_archive archive_{};
  bool open_ = false;
};

std::string DuplicateKey(std::string path) {
#if defined(_WIN32)
  std::transform(path.begin(), path.end(), path.begin(), [](unsigned char c) { return char(std::tolower(c)); });
#endif
  return path;
}

bool IsReleaseManifest(std::string_view path) {
  if (path == kRecompLauncherManifest) {
    return true;
  }
  const size_t slash = path.find('/');
  if (slash == std::string_view::npos || path.substr(slash + 1) != kRecompLauncherManifest) {
    return false;
  }
  constexpr std::string_view prefix = "CatherineFullBodyPC-v";
  constexpr std::string_view suffix = "-windows-x64";
  const std::string_view folder = path.substr(0, slash);
  if (!folder.starts_with(prefix) || !folder.ends_with(suffix) || folder.size() <= prefix.size() + suffix.size()) {
    return false;
  }
  const std::string_view text = folder.substr(prefix.size(), folder.size() - prefix.size() - suffix.size());
  const auto version = ParseVersion(text);
  return version && version->CoreString() == text;
}

bool ReadArchive(const std::filesystem::path& archive, const ZipLimits& limits, std::vector<std::uint8_t>& data,
                 std::string& error) {
  std::error_code ec;
  const std::uintmax_t size = std::filesystem::file_size(archive, ec);
  if (ec) {
    error = "Cannot read the downloaded update.";
    return false;
  }
  if (size > limits.max_archive_bytes) {
    error = "The downloaded update is too large.";
    return false;
  }
  std::ifstream file(archive, std::ios::binary);
  if (!file) {
    error = "Cannot read the downloaded update.";
    return false;
  }
  data.resize(size_t(size));
  if (!data.empty()) {
    file.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size()));
  }
  if (!file || size_t(file.gcount()) != data.size()) {
    error = "Cannot read the downloaded update.";
    return false;
  }
  return true;
}

}  // namespace

bool IsSymlinkZipEntry(std::uint32_t external_attributes) {
  const std::uint32_t mode = external_attributes >> 16;
  return (mode & 0170000u) == 0120000u;
}

bool ExtractZip(const std::filesystem::path& archive, const std::filesystem::path& destination,
                const ZipLimits& limits, std::string& error) {
  error.clear();
  std::error_code ec;
  std::filesystem::create_directories(destination, ec);
  if (ec || !std::filesystem::is_directory(destination, ec)) {
    error = "Cannot create the update staging folder.";
    return false;
  }

  std::vector<std::uint8_t> bytes;
  if (!ReadArchive(archive, limits, bytes, error)) {
    return false;
  }
  ZipArchive zip;
  if (!zip.Open(bytes)) {
    error = "The downloaded update is not a valid ZIP archive.";
    return false;
  }

  const mz_uint entries = mz_zip_reader_get_num_files(&zip.get());
  if (entries > limits.max_entries) {
    error = "The update archive holds too many files.";
    return false;
  }
  std::set<std::string> names;
  std::uint64_t total = 0;
  for (mz_uint index = 0; index < entries; ++index) {
    mz_zip_archive_file_stat stat{};
    if (mz_zip_reader_file_stat(&zip.get(), index, &stat) == MZ_FALSE) {
      error = "The update archive is damaged.";
      return false;
    }
    const mz_uint name_size = mz_zip_reader_get_filename(&zip.get(), index, nullptr, 0);
    if (name_size <= 1) {
      error = "The update archive holds an entry without a name.";
      return false;
    }
    std::vector<char> name(name_size);
    mz_zip_reader_get_filename(&zip.get(), index, name.data(), name_size);
    const std::string raw_name(name.data(), name_size - 1);
    const bool directory = stat.m_is_directory || (!raw_name.empty() && raw_name.back() == '/');
    std::string normalized;
    std::string reason;
    if (!NormalizeRelativePath(raw_name, normalized, &reason)) {
      error = "The update archive contains an unsafe path (" + reason + ").";
      return false;
    }
    if ((IsProtectedRelativePath(normalized) || normalized == kRecompLauncherManifest) &&
        (directory || !IsReleaseManifest(normalized))) {
      error = "The update archive contains a protected path: " + normalized + ".";
      return false;
    }
    if (!names.insert(DuplicateKey(normalized)).second) {
      error = "The update archive contains the same path twice: " + normalized + ".";
      return false;
    }
    if (directory) {
      continue;
    }
    if (stat.m_is_encrypted || !stat.m_is_supported) {
      error = "The update archive uses an unsupported entry.";
      return false;
    }
    if (IsSymlinkZipEntry(stat.m_external_attr)) {
      error = "The update archive contains a symbolic link: " + normalized + ".";
      return false;
    }
    if (stat.m_uncomp_size > limits.max_total_bytes || total > limits.max_total_bytes - stat.m_uncomp_size) {
      error = "The update archive is too large when unpacked.";
      return false;
    }
    total += stat.m_uncomp_size;

    std::vector<std::uint8_t> data(size_t(std::max<mz_uint64>(stat.m_uncomp_size, 1)));
    if (mz_zip_reader_extract_to_mem(&zip.get(), index, data.data(), size_t(stat.m_uncomp_size), 0) == MZ_FALSE) {
      error = "The update archive is damaged.";
      return false;
    }

    const std::filesystem::path target = destination / PathFromUtf8(normalized);
    if (!PathIsWithin(target, destination)) {
      error = "The update archive contains a path outside the staging folder.";
      return false;
    }
    const std::filesystem::path parent = target.parent_path();
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      error = "Cannot create the update staging folder.";
      return false;
    }
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) {
      error = "Cannot write the update file " + normalized + ".";
      return false;
    }
    if (stat.m_uncomp_size > 0) {
      out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(stat.m_uncomp_size));
    }
    out.close();
    if (!out) {
      error = "Cannot write the update file " + normalized + ".";
      return false;
    }
  }
  return true;
}

bool ResolveStagingRoot(const std::filesystem::path& staging, const std::vector<std::string>& required_files,
                        std::filesystem::path& root, std::string& error) {
  error.clear();
  const auto has_required = [&](const std::filesystem::path& base) {
    for (const std::string& required : required_files) {
      std::string normalized;
      if (!NormalizeRelativePath(required, normalized) ||
          !IsRegularFile(base / PathFromUtf8(normalized))) {
        return false;
      }
    }
    return true;
  };

  if (required_files.empty() || has_required(staging)) {
    root = staging;
    return true;
  }

  std::error_code ec;
  std::vector<std::filesystem::path> directories;
  size_t files = 0;
  for (std::filesystem::directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec)) {
    const std::filesystem::file_status status = it->symlink_status(ec);
    if (ec) {
      break;
    }
    if (std::filesystem::is_directory(status)) {
      directories.push_back(it->path());
    } else {
      ++files;
    }
  }
  if (ec || files != 0 || directories.size() != 1) {
    error = "The update does not contain " + required_files.front() + ".";
    return false;
  }
  if (!has_required(directories.front())) {
    error = "The update does not contain " + required_files.front() + ".";
    return false;
  }
  root = directories.front();
  return true;
}

bool ValidateStaging(const std::filesystem::path& staging, const std::vector<std::string>& required_files,
                     std::string& error) {
  error.clear();
  std::error_code ec;
  if (!std::filesystem::is_directory(staging, ec)) {
    error = "The update staging folder is missing.";
    return false;
  }
  size_t count = 0;
  std::uint64_t total = 0;
  for (std::filesystem::recursive_directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec)) {
    const std::filesystem::file_status status = it->symlink_status(ec);
    if (ec) {
      break;
    }
    if (std::filesystem::is_symlink(status)) {
      error = "The update staging folder contains a symbolic link.";
      return false;
    }
    const std::filesystem::path relative = it->path().lexically_relative(staging);
    const auto generic = relative.generic_u8string();
    const std::string path(generic.begin(), generic.end());
    std::string reason;
    if (!IsSafeRelativePath(path, &reason)) {
      error = "The update staging folder contains an unsafe path (" + reason + ").";
      return false;
    }
    if (IsProtectedRelativePath(path) ||
        (path == kRecompLauncherManifest && !IsRegularFile(it->path()))) {
      error = "The update staging folder contains a protected path: " + path + ".";
      return false;
    }
    if (std::filesystem::is_directory(status)) {
      continue;
    }
    if (!std::filesystem::is_regular_file(status)) {
      error = "The update staging folder contains an unsupported file.";
      return false;
    }
    const std::uintmax_t size = it->file_size(ec);
    if (ec) {
      break;
    }
    constexpr std::uint64_t kMaxStagedBytes = 1ull << 30;
    if (size > kMaxStagedBytes || total > kMaxStagedBytes - size) {
      error = "The update staging folder is too large.";
      return false;
    }
    total += size;
    ++count;
  }
  if (ec) {
    error = "Cannot read the update staging folder.";
    return false;
  }
  if (count == 0) {
    error = "The update archive is empty.";
    return false;
  }
  for (const std::string& required : required_files) {
    std::string normalized;
    if (!NormalizeRelativePath(required, normalized)) {
      error = "The updater requires an invalid file: " + required + ".";
      return false;
    }
    const std::filesystem::path target = staging / PathFromUtf8(normalized);
    if (!PathIsWithin(target, staging) || !IsRegularFile(target)) {
      error = "The update is missing " + normalized + ".";
      return false;
    }
  }
  return true;
}

std::vector<std::string> ListStagingFiles(const std::filesystem::path& staging, std::string& error) {
  error.clear();
  std::vector<std::string> files;
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec)) {
    const std::filesystem::file_status status = it->symlink_status(ec);
    if (ec) {
      break;
    }
    if (!std::filesystem::is_regular_file(status) || std::filesystem::is_symlink(status)) {
      continue;
    }
    const std::string path = Utf8Path(it->path().lexically_relative(staging));
    if (!IsSafeRelativePath(path) || IsProtectedRelativePath(path)) {
      error = "The update staging folder contains an unsafe path.";
      return {};
    }
    files.push_back(path);
  }
  if (ec) {
    error = "Cannot read the update staging folder.";
    return {};
  }
  std::sort(files.begin(), files.end());
  return files;
}

namespace {

bool ReadAt(std::ifstream& in, std::uint64_t offset, void* data, size_t size) {
  in.clear();
  in.seekg(std::streamoff(offset));
  in.read(static_cast<char*>(data), std::streamsize(size));
  return bool(in);
}

std::uint16_t U16(const unsigned char* p) {
  return std::uint16_t(p[0] | (p[1] << 8));
}

std::uint32_t U32(const unsigned char* p) {
  return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}

std::string LowerAscii(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return text;
}

struct PeSection {
  std::uint32_t address = 0;
  std::uint32_t size = 0;
  std::uint32_t raw = 0;
  std::uint32_t raw_size = 0;
};

bool FileOffset(const std::vector<PeSection>& sections, std::uint32_t rva, std::uint64_t& offset) {
  for (const PeSection& section : sections) {
    if (rva >= section.address && rva - section.address < section.size &&
        rva - section.address < section.raw_size) {
      offset = std::uint64_t(section.raw) + (rva - section.address);
      return true;
    }
  }
  return false;
}

}  // namespace

bool ReadPeImports(const std::filesystem::path& file, std::vector<std::string>& imports, std::string& error) {
  imports.clear();
  error = "The update contains a damaged program: " + Utf8Path(file.filename()) + ".";
  std::ifstream in(file, std::ios::binary);
  unsigned char dos[64];
  if (!in || !ReadAt(in, 0, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') {
    return false;
  }
  const std::uint32_t pe = U32(dos + 0x3c);
  unsigned char header[24];
  if (!ReadAt(in, pe, header, sizeof(header)) || header[0] != 'P' || header[1] != 'E' || header[2] || header[3]) {
    return false;
  }
  const std::uint16_t section_count = U16(header + 6);
  const std::uint16_t optional_size = U16(header + 20);
  if (section_count == 0 || section_count > 96 || optional_size < 2) {
    return false;
  }
  std::vector<unsigned char> optional(optional_size);
  if (!ReadAt(in, std::uint64_t(pe) + 24, optional.data(), optional.size())) {
    return false;
  }
  const std::uint16_t magic = U16(optional.data());
  const size_t directory_count_at = magic == 0x20b ? 108 : magic == 0x10b ? 92 : 0;
  if (directory_count_at == 0 || optional.size() < directory_count_at + 4 + 16) {
    return false;
  }
  const std::uint32_t import_rva =
      U32(&optional[directory_count_at]) < 2 ? 0 : U32(&optional[directory_count_at + 4 + 8]);
  if (import_rva == 0) {
    error.clear();
    return true;
  }

  std::vector<unsigned char> table(size_t(section_count) * 40);
  if (!ReadAt(in, std::uint64_t(pe) + 24 + optional_size, table.data(), table.size())) {
    return false;
  }
  std::vector<PeSection> sections(section_count);
  for (size_t i = 0; i < sections.size(); ++i) {
    const unsigned char* entry = &table[i * 40];
    sections[i].size = std::max(U32(entry + 8), U32(entry + 16));
    sections[i].address = U32(entry + 12);
    sections[i].raw_size = U32(entry + 16);
    sections[i].raw = U32(entry + 20);
  }

  for (std::uint32_t index = 0; index < 4096; ++index) {
    std::uint64_t at = 0;
    unsigned char descriptor[20];
    if (!FileOffset(sections, import_rva + index * 20, at) || !ReadAt(in, at, descriptor, sizeof(descriptor))) {
      return false;
    }
    if (std::all_of(std::begin(descriptor), std::end(descriptor), [](unsigned char c) { return c == 0; })) {
      error.clear();
      return true;
    }
    std::uint64_t name_at = 0;
    if (!FileOffset(sections, U32(descriptor + 12), name_at)) {
      return false;
    }
    char text[257] = {};
    in.clear();
    in.seekg(std::streamoff(name_at));
    in.read(text, 256);
    const std::string name(text, size_t(std::find(text, text + 256, '\0') - text));
    if (name.empty() || name.size() > 255 || name.find_first_of("/\\:") != std::string::npos) {
      return false;
    }
    imports.push_back(LowerAscii(name));
  }
  return false;
}

bool IsWindowsDll(std::string_view name) {
  const std::string lower = LowerAscii(std::string(name));
  // vulkan-1.dll comes with the graphics driver, as tools\_release.ps1 treats it.
  if (lower.starts_with("api-ms-win-") || lower.starts_with("ext-ms-") || lower == "vulkan-1.dll") {
    return true;
  }
#if defined(_WIN32)
  wchar_t folder[MAX_PATH];
  const UINT length = GetSystemDirectoryW(folder, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return false;
  }
  std::error_code ec;
  return std::filesystem::is_regular_file(std::filesystem::path(folder) / PathFromUtf8(lower), ec);
#else
  return false;
#endif
}

// Windows loads a program's DLLs from its own folder first, then its own system folder; the package brings the rest.
bool ValidateRuntimeDependencies(const std::filesystem::path& staging, const std::vector<std::string>& programs,
                                 const std::function<bool(std::string_view)>& is_system_dll, std::string& error) {
  error.clear();
  std::map<std::string, std::filesystem::path> staged;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec)) {
    if (IsRegularFile(it->path())) {
      staged.emplace(LowerAscii(Utf8Path(it->path().filename())), it->path());
    }
  }
  if (ec) {
    error = "Cannot read the update staging folder.";
    return false;
  }
  std::vector<std::string> queue;
  for (const std::string& program : programs) {
    const std::string name = LowerAscii(program);
    if (!staged.count(name)) {
      error = "The update is missing " + program + ".";
      return false;
    }
    queue.push_back(name);
  }
  std::set<std::string> visited;
  while (!queue.empty()) {
    const std::string module = queue.back();
    queue.pop_back();
    if (!visited.insert(module).second) {
      continue;
    }
    std::vector<std::string> imports;
    if (!ReadPeImports(staged[module], imports, error)) {
      return false;
    }
    for (const std::string& name : imports) {
      if (staged.count(name)) {
        queue.push_back(name);
      } else if (!(is_system_dll ? is_system_dll(name) : IsWindowsDll(name))) {
        error = "The update is missing " + name + ", which " + module + " needs.";
        return false;
      }
    }
  }
  return true;
}

}  // namespace trg::update
