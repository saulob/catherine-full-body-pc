// Updater tests: semantic versions, release parsing, SHA-256, ZIP path safety, staging validation and rollback.
// Run: cfb-update-tests

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "update_config.h"
#include "updater/github_release.h"
#include "updater/install_transaction.h"
#include "updater/sha256.h"
#include <miniz.h>
#include "updater/update_job.h"
#include "updater/update_paths.h"
#include "updater/update_platform.h"
#include "updater/update_zip.h"
#include "updater/url_policy.h"
#include "updater/version.h"

#include "support/loopback_url.h"
#include "support/test_isolation.h"
#if defined(_WIN32)
#include "support/windows_junction.h"
#else
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#endif

using namespace trg::update;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

class TempDir {
 public:
  TempDir() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    parent_ = std::filesystem::canonical(std::filesystem::temp_directory_path());
    if (PathIsWithin(parent_, CFB_SOURCE_DIR) ||
        std::any_of(parent_.begin(), parent_.end(), [](const auto& part) {
          return part == ".git" || part == ".claude";
        })) {
      throw std::runtime_error("Updater tests need a temporary directory outside the repository.");
    }
    path = parent_ / ("cfb-update-tests-" + std::to_string(now));
    if (!std::filesystem::create_directory(path)) {
      throw std::runtime_error("Cannot create a unique updater test directory.");
    }
  }
  ~TempDir() {
    std::error_code ec;
    if (path.parent_path() != parent_ || !Utf8Path(path.filename()).starts_with("cfb-update-tests-") ||
        std::filesystem::canonical(path, ec) != path || ec) {
      std::fputs("Unexpected updater test directory. Cleanup stopped.\n", stderr);
      std::abort();
    }
    std::filesystem::remove_all(path, ec);
    if (ec) {
      std::fprintf(stderr, "Cannot clean updater test directory: %s\n", Utf8Path(path).c_str());
      std::abort();
    }
  }
  std::filesystem::path path;

 private:
  std::filesystem::path parent_;
};

void WriteFile(const std::filesystem::path& path, const std::string& content) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(content.data(), std::streamsize(content.size()));
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

std::string MakeZip(const std::vector<std::pair<std::string, std::string>>& entries) {
  mz_zip_archive archive{};
  if (mz_zip_writer_init_heap(&archive, 0, 0) == MZ_FALSE) {
    return {};
  }
  for (const auto& [name, content] : entries) {
    if (mz_zip_writer_add_mem(&archive, name.c_str(), content.data(), content.size(), MZ_BEST_COMPRESSION) ==
        MZ_FALSE) {
      mz_zip_writer_end(&archive);
      return {};
    }
  }
  void* data = nullptr;
  size_t size = 0;
  if (mz_zip_writer_finalize_heap_archive(&archive, &data, &size) == MZ_FALSE) {
    mz_zip_writer_end(&archive);
    return {};
  }
  std::string result(static_cast<const char*>(data), size);
  mz_free(data);
  mz_zip_writer_end(&archive);
  return result;
}

void TestVersions() {
  std::printf("semantic versions\n");
  const auto v060 = ParseVersion("v0.6.0");
  const auto v060_plain = ParseVersion("0.6.0");
  const auto v0610 = ParseVersion("0.6.10");
  const auto v070 = ParseVersion("0.7.0");
  const auto v100 = ParseVersion("1.0.0");
  CHECK(v060 && v060_plain && v0610 && v070 && v100);
  CHECK(*v060 == *v060_plain);
  CHECK(!(*v0610 < *v060));
  CHECK(*v060 < *v0610);
  CHECK(*v0610 < *v070);
  CHECK(*v070 < *v100);
  CHECK(v060->CoreString() == "0.6.0");
  CHECK(v100->ToString() == "1.0.0");

  const auto rc = ParseVersion("0.3.2-rc1");
  const auto rc2 = ParseVersion("0.3.2-rc.2");
  const auto rc10 = ParseVersion("0.3.2-rc.10");
  const auto stable = ParseVersion("0.3.2");
  CHECK(rc && rc2 && rc10 && stable);
  CHECK(*rc < *stable);
  CHECK(*rc2 < *rc10);
  const auto with_build = ParseVersion("0.3.2+abc");
  CHECK(with_build && with_build->build == "abc");
  CHECK(with_build && SemanticVersion::Compare(*with_build, *stable) == 0);
  CHECK(ParseVersion("0.3.2-rc1+build.5")->prerelease.size() == 1);

  CHECK(!ParseVersion("1.0"));
  CHECK(!ParseVersion("1.0.0.0"));
  CHECK(!ParseVersion("01.0.0"));
  CHECK(!ParseVersion("1.0.0-"));
  CHECK(!ParseVersion("v"));
  CHECK(ParseVersion("V0.6.1").has_value());
}

void TestReleases() {
  std::printf("release JSON\n");
  constexpr const char* kJson = R"({
    "tag_name": "v0.7.0",
    "draft": false,
    "prerelease": false,
    "html_url": "https://github.com/saulob/catherine-full-body-pc/releases/tag/v0.7.0",
    "assets": [
      {"name": "CatherineFullBodyPC-v0.7.0-windows-x64.zip",
       "browser_download_url": "https://github.com/example/release.zip",
       "size": 123456,
       "digest": "sha256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"},
      {"name": "CatherineFullBodyPC-v0.7.0-windows-x64.zip.sha256",
       "browser_download_url": "https://github.com/example/release.zip.sha256",
       "size": 107,
       "digest": "sha256:BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"}
    ]
  })";

  std::string error;
  const std::optional<Release> release = ParseRelease(kJson, &error);
  CHECK(release.has_value());
  CHECK(error.empty());
  if (!release) {
    return;
  }
  CHECK(release->tag == "v0.7.0");
  CHECK(release->version.CoreString() == "0.7.0");
  CHECK(IsInstallableRelease(*release));
  CHECK(release->html_url.rfind("https://", 0) == 0);
  CHECK(release->assets.size() == 2);
  const ReleaseAsset* asset = FindAsset(*release, "CatherineFullBodyPC-v0.7.0-windows-x64.zip");
  CHECK(asset != nullptr);
  CHECK(asset && asset->size == 123456);
  CHECK(asset && asset->sha256() ==
                     "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
  CHECK(FindAsset(*release, "CatherineFullBodyPC-v0.7.1-windows-x64.zip") == nullptr);
  CHECK(FindAsset(*release, "CatherineFullBody-v0.7.0-windows-x64.zip") == nullptr);
  CHECK(FindAsset(*release, "CatherineFullBodyPC-v0.7.0-x86_64.AppImage") == nullptr);
  CHECK(FindAsset(*release, "CatherineFullBodyPC-v0.7.0-windows-x64.zip.sha256.txt") == nullptr);

  const std::optional<Release> draft = ParseRelease(R"({
    "tag_name":"v0.7.1","draft":true,"prerelease":false,"assets":[]
  })");
  CHECK(draft && !IsInstallableRelease(*draft));
  const std::optional<Release> prerelease = ParseRelease(R"({
    "tag_name":"v0.7.1-rc1","draft":false,"prerelease":true,"assets":[]
  })");
  CHECK(prerelease && !IsInstallableRelease(*prerelease));
  const std::optional<Release> prerelease_tag = ParseRelease(R"({
    "tag_name":"v0.7.1-rc1","draft":false,"prerelease":false,"assets":[]
  })");
  CHECK(prerelease_tag && !IsInstallableRelease(*prerelease_tag));

  CHECK(!ParseRelease(R"({"tag_name": 42})").has_value());
  CHECK(!ParseRelease(R"({"tag_name": "not-a-version"})").has_value());
  CHECK(!ParseRelease("[]").has_value());
  CHECK(!ParseRelease("{").has_value());
  CHECK(!ParseRelease(R"({"tag_name":"v0.7.0","assets":{}})").has_value());
  CHECK(!ParseRelease(R"({"tag_name":"v0.7.0","assets":[{"name":"x"}]})").has_value());

  CHECK(ParseSha256Digest("sha256:abc") == std::nullopt);
  CHECK(ParseSha256Digest("md5:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") == std::nullopt);
  CHECK(ParseSha256Digest("SHA256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA") ==
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
  CHECK(ParseSha256File("ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789  "
                        "CatherineFullBodyPC-v0.7.0-windows-x64.zip\n") ==
        "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789");
  CHECK(ParseSha256File("not-a-hash  CatherineFullBodyPC-v0.7.0-windows-x64.zip") == std::nullopt);
}

void TestSha256() {
  std::printf("SHA-256\n");
  CHECK(Sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK(Sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  const std::string long_text(1000000, 'a');
  CHECK(Sha256Hex(long_text) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
  CHECK(Sha256Hex("The quick brown fox jumps over the lazy dog") ==
        "d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592");
  CHECK(Sha256Hex("tampered") != Sha256Hex("original"));

  TempDir temp;
  const std::filesystem::path file = temp.path / "hash.bin";
  WriteFile(file, "abc");
  std::string error;
  CHECK(Sha256FileHex(file, error) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(error.empty());

  const std::filesystem::path missing = temp.path / std::filesystem::path(u8"漢字.bin");
  bool threw = false;
  try {
    CHECK(Sha256FileHex(missing, error).empty());
  } catch (const std::exception&) {
    threw = true;
  }
  CHECK(!threw && error.find(Utf8Path(missing.filename())) != std::string::npos);
}

void TestZipAndStaging() {
  std::printf("ZIP extraction and staging\n");
  TempDir temp;
  std::string error;

  const std::filesystem::path wrapped_archive = temp.path / "wrapped.zip";
  const std::string wrapped = MakeZip({
      {"CatherineFullBodyPC-v0.7.0-windows-x64/catherine_full_body.exe", "launcher"},
      {"CatherineFullBodyPC-v0.7.0-windows-x64/recomplauncher.json", "{}"},
      {"CatherineFullBodyPC-v0.7.0-windows-x64/assets/launcher/header-art.png", "art"},
      {"CatherineFullBodyPC-v0.7.0-windows-x64/licenses/THIRD-PARTY-LICENSES.txt", "license"},
  });
  CHECK(!wrapped.empty());
  WriteFile(wrapped_archive, wrapped);
  const std::filesystem::path wrapped_staging = temp.path / "wrapped-staging";
  CHECK(ExtractZip(wrapped_archive, wrapped_staging, {}, error));
  std::filesystem::path wrapped_root;
  CHECK(ResolveStagingRoot(wrapped_staging, {"catherine_full_body.exe"}, wrapped_root, error));
  CHECK(wrapped_root == wrapped_staging / "CatherineFullBodyPC-v0.7.0-windows-x64");
  CHECK(ReadFile(wrapped_root / "catherine_full_body.exe") == "launcher");
  CHECK(ValidateStaging(wrapped_root, {"catherine_full_body.exe", "assets/launcher/header-art.png"}, error));
  CHECK(ListStagingFiles(wrapped_root, error).size() == 4);
  CHECK(ReadFile(wrapped_root / "recomplauncher.json") == "{}");

  const std::filesystem::path flat_archive = temp.path / "flat.zip";
  WriteFile(flat_archive, MakeZip({{"catherine_full_body.exe", "launcher"},
                                   {"recomplauncher.json", "{}"},
                                   {"assets/launcher/header-art.png", "art"},
                                   {"licenses/THIRD-PARTY-LICENSES.txt", "license"}}));
  const std::filesystem::path flat_staging = temp.path / "flat-staging";
  CHECK(ExtractZip(flat_archive, flat_staging, {}, error));
  std::filesystem::path flat_root;
  CHECK(ResolveStagingRoot(flat_staging, {"catherine_full_body.exe"}, flat_root, error));
  CHECK(flat_root == flat_staging);
  CHECK(ValidateStaging(flat_root, {"catherine_full_body.exe"}, error));

  WriteFile(flat_root / "game" / "eboot.bin", "game");
  CHECK(!ValidateStaging(flat_root, {"catherine_full_body.exe"}, error));
  std::filesystem::remove_all(flat_root / "game");

  WriteFile(flat_root / "cfb.ini", "settings");
  CHECK(!ValidateStaging(flat_root, {"catherine_full_body.exe"}, error));
  std::filesystem::remove(flat_root / "cfb.ini");

  WriteFile(flat_root / "logs" / "a.log", "log");
  CHECK(!ValidateStaging(flat_root, {"catherine_full_body.exe"}, error));
  std::filesystem::remove_all(flat_root / "logs");

  CHECK(!ValidateStaging(flat_root, {"missing.exe"}, error));

  const std::vector<std::string> unsafe_names = {
      "../evil",        "C:/evil",         "C:\\evil",       "\\\\server\\share", "a/../../b",
      "a\\..\\b",       "a//b",            "game/eboot.bin", "user/cfb.ini",      "user/online_identity.ini",
      "logs/a.log",     "cache/a.spv",     "savedata/SAVE0.DAT", "user/bug_reports.json", "sce_sys/param.sfo",
      "cfb.ini",        "eboot.bin",       "param.sfo",      "bug_reports.json",  "a/b.",
      "con",            "C:evil",          "user/trophy/NPWR00000_00/TROPHY.TRP", "RECOMPLAUNCHER.JSON",
      "recomplauncher.json/", "recomplauncher.json/file.txt", "licenses/recomplauncher.json",
      "CatherineFullBodyPC-v1.6.1-windows-x64/assets/recomplauncher.json",
      "CatherineFullBodyPC-v1.6.1-windows-x64/game/prepared/CUSA14836-1.00/eboot.bin",
      "online-instances/a/user/cfb.ini", "CatherineFullBodyPC-v1.6.1-windows-x64/logs/session.log",
  };
  int rejected = 0;
  for (const std::string& name : unsafe_names) {
    const std::filesystem::path unsafe_archive = temp.path / "unsafe.zip";
    const std::string bytes = MakeZip({{name, name.ends_with('/') ? "" : "payload"}});
    CHECK(!bytes.empty());
    WriteFile(unsafe_archive, bytes);
    const std::filesystem::path unsafe_staging = temp.path / "unsafe-staging";
    std::filesystem::remove_all(unsafe_staging);
    if (!ExtractZip(unsafe_archive, unsafe_staging, {}, error)) {
      ++rejected;
    }
    CHECK(!std::filesystem::exists(temp.path / "evil"));
  }
  CHECK(rejected == int(unsafe_names.size()));
  CHECK(IsSymlinkZipEntry(0120000u << 16));
  CHECK(!IsSymlinkZipEntry(0100644u << 16));
  CHECK(!IsSymlinkZipEntry(0));

  const std::filesystem::path two_folders = temp.path / "two-folders.zip";
  WriteFile(two_folders, MakeZip({{"one/catherine_full_body.exe", "one"}, {"two/catherine_full_body.exe", "two"}}));
  const std::filesystem::path two_staging = temp.path / "two-staging";
  CHECK(ExtractZip(two_folders, two_staging, {}, error));
  std::filesystem::path two_root;
  CHECK(!ResolveStagingRoot(two_staging, {"catherine_full_body.exe"}, two_root, error));

  const std::filesystem::path dot_archive = temp.path / "dot.zip";
  WriteFile(dot_archive, MakeZip({{"./catherine_full_body.exe", "launcher"}}));
  const std::filesystem::path dot_staging = temp.path / "dot-staging";
  CHECK(ExtractZip(dot_archive, dot_staging, {}, error));
  CHECK(std::filesystem::exists(dot_staging / "catherine_full_body.exe"));
}

bool MakeDirectoryLink(const std::filesystem::path& link, const std::filesystem::path& target) {
#if defined(_WIN32)
  return MakeJunction(link, target);
#else
  std::error_code ec;
  std::filesystem::create_directory_symlink(target, link, ec);
  return !ec;
#endif
}

// A link planted in the staging folder, or a file already there, never receives a file of the archive.
void TestLinkedStaging() {
  std::printf("staging links and existing files\n");
  TempDir temp;
  std::string error;
  std::error_code ec;
  const std::filesystem::path elsewhere = temp.path / "elsewhere";
  WriteFile(elsewhere / "sentinel.txt", "keep");
  const std::filesystem::path archive = temp.path / "linked.zip";
  WriteFile(archive, MakeZip({{"catherine_full_body.exe", "launcher"}, {"bin/payload.dll", "payload"}}));

  const std::filesystem::path occupied = temp.path / "occupied";
  WriteFile(occupied / "catherine_full_body.exe", "old");
  CHECK(!ExtractZip(archive, occupied, {}, error));
  CHECK(ReadFile(occupied / "catherine_full_body.exe") == "old");

  const std::filesystem::path linked = temp.path / "linked";
  std::filesystem::create_directories(linked);
  CHECK(MakeDirectoryLink(linked / "bin", elsewhere));
  CHECK(!ExtractZip(archive, linked, {}, error));
  CHECK(!std::filesystem::exists(elsewhere / "payload.dll"));
  CHECK(ReadFile(elsewhere / "sentinel.txt") == "keep");
  WriteFile(linked / "catherine_full_body.exe", "launcher");
  CHECK(!ValidateStaging(linked, {}, error));
  CHECK(ListStagingFiles(linked, error).empty() && !error.empty());
  CHECK(std::filesystem::remove(linked / "bin", ec));
  CHECK(ReadFile(elsewhere / "sentinel.txt") == "keep");
}

// A workspace as the launcher makes one: directly in the temporary folder and marked as this program's.
std::filesystem::path MakeWorkspace() {
  static int count = 0;
  const std::filesystem::path workspace =
      std::filesystem::temp_directory_path() / (std::string(kWorkspacePrefix) + "test-" + std::to_string(++count));
  if (!std::filesystem::create_directory(workspace) || !MarkUpdateWorkspace(workspace)) {
    throw std::runtime_error("Cannot create a test workspace.");
  }
  return workspace;
}

std::filesystem::path MakeJob(UpdateJob& job, const std::filesystem::path& temp, const std::string& manifest_text) {
  const std::filesystem::path workspace = MakeWorkspace();
  const std::filesystem::path install = temp / "install dir";
  const std::filesystem::path staging = workspace / "staging";
  const std::filesystem::path backup = workspace / "backup";
  const std::filesystem::path manifest = temp / "manifest.txt";
  std::filesystem::create_directories(install);
  std::filesystem::create_directories(staging);
  WriteFile(manifest, manifest_text);
  job = {};
  job.parent_pid = 1234;
  job.install_dir = install;
  job.staging_dir = staging;
  job.backup_dir = backup;
  job.manifest_file = manifest;
  job.restart_executable = install / "catherine_full_body.exe";
  job.log_file = temp / "updater.log";
  return install;
}

void TestJobs() {
  std::printf("update jobs\n");
  TempDir temp;
  UpdateJob job;
  const std::filesystem::path install = MakeJob(job, temp.path, "catherine_full_body.exe\n");
  WriteFile(install / "catherine_full_body.exe", "old launcher");
  WriteFile(job.staging_dir / "catherine_full_body.exe", "launcher");
  job.restart_arguments = {"--user=with space", "--launcher", ""};

  std::string error;
  const std::filesystem::path job_file = temp.path / "job.txt";
  CHECK(WriteUpdateJob(job_file, job, error));
  const std::optional<UpdateJob> read = ReadUpdateJob(job_file, error);
  CHECK(read.has_value());
  if (read) {
    CHECK(read->parent_pid == 1234);
    CHECK(read->install_dir == install);
    CHECK(read->restart_arguments == job.restart_arguments);
  }

  CHECK(ValidateInstallJob(job, error));

  UpdateJob inside = job;
  inside.staging_dir = install / "staging";
  std::filesystem::create_directories(inside.staging_dir);
  CHECK(!ValidateInstallJob(inside, error));

  UpdateJob elsewhere = job;
  elsewhere.backup_dir = std::filesystem::temp_directory_path().parent_path() / "backup";
  CHECK(!ValidateInstallJob(elsewhere, error) && error.find("temporary folder") != std::string::npos);

  UpdateJob relative = job;
  relative.manifest_file = "manifest.txt";
  CHECK(!ValidateInstallJob(relative, error));

  UpdateJob outside = job;
  outside.restart_executable = temp.path / "elsewhere.exe";
  CHECK(!ValidateInstallJob(outside, error));

  UpdateJob no_manifest = job;
  no_manifest.manifest_file = temp.path / "missing.txt";
  CHECK(!ValidateInstallJob(no_manifest, error));
}

void TestManifest() {
  std::printf("manifest validation\n");
  TempDir temp;
  UpdateJob job;
  const std::filesystem::path install = MakeJob(job, temp.path, "../evil\n");
  WriteFile(install / "catherine_full_body.exe", "old launcher");
  WriteFile(job.staging_dir / "catherine_full_body.exe", "new launcher");
  std::string error;
  InstallOutcome outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kInvalidJob);
  CHECK(ReadFile(install / "catherine_full_body.exe") == "old launcher");

  WriteFile(job.manifest_file, "user/cfb.ini\n");
  WriteFile(job.staging_dir / "user" / "cfb.ini", "replacement");
  outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kInvalidJob);
  CHECK(ReadFile(install / "catherine_full_body.exe") == "old launcher");

  WriteFile(job.manifest_file, "missing.dll\n");
  outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kInvalidJob);

  WriteFile(job.manifest_file, "");
  outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kInvalidJob);

  WriteFile(job.manifest_file, "catherine_full_body.exe\nrexruntime.dll\ncatherine_full_body.exe\nrecomplauncher.json\n");
  WriteFile(job.staging_dir / "rexruntime.dll", "new runtime");
  WriteFile(job.staging_dir / "recomplauncher.json", "first manifest");
  outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kSuccess);
  CHECK(ReadFile(install / "catherine_full_body.exe") == "new launcher");
  CHECK(ReadFile(install / "rexruntime.dll") == "new runtime");
  CHECK(ReadFile(install / "recomplauncher.json") == "first manifest");
}

// Every directory and file the program keeps for the player, as the launcher and the game lay them out, and the
// settings files beside the program when the settings path names the installation folder itself.
const std::vector<std::pair<std::string, std::string>>& PlayerData() {
  static const std::vector<std::pair<std::string, std::string>> files = {
      {"game/Catherine.Full.Body.v1.00-USA-CUSA13836.pkg", "package"},
      {"game/prepared/CUSA14836-1.00/eboot.bin", "prepared game"},
      {"game/prepared/CUSA14836-1.00/data/Base.cpk", "prepared data"},
      {"game/image/CUSA14836-1.00/boot.bin", "boot image"},
      {"game/image/CUSA14836-1.00/image.json", "image record"},
      {"user/cfb.ini", "player settings"},
      {"user/keys.json", "keys"},
      {"user/savedata/1/CUSA14836/SAVE0.DAT", "save data"},
      {"user/savedata/1/CUSA14836/SAVE0.sce_sys/param.bin", "save metadata"},
      {"user/trophy/NPWR12345_00/trophy.dat", "trophies"},
      {"user/shader/CUSA14836/pipeline.bin", "shader cache"},
      {"user/cache/CUSA14836/0x0000000000af9a8b_0.spv", "shader cache"},
      {"user/cache/CUSA14836/pipeline-binaries/0x1.bin", "pipeline cache"},
      {"user/cache/pipeline.cache", "cache"},
      {"user/online_identity.ini", "online identity"},
      {"user/bug_reports.json", "receipts"},
      {"user/bug_report_pending.json", "pending reports"},
      {"user/bug_report_pending.lock", "report lock"},
      {"user/gamecontrollerdb.txt", "mappings"},
      {"user/test-client-a/cfb.ini", "instance settings"},
      {"logs/catherine_full_body_001.log", "log"},
      {"logs/catherine_full_body_001.dmp", "dump"},
      {"online-instances/a/user/cfb.ini", "instance"},
      {"cfb.ini", "root settings"},
      {"gamecontrollerdb.txt", "root mappings"},
      {"online_identity.ini", "root identity"},
      {"bug_reports.json", "root receipts"},
      {"trg-updater.log", "updater log"},
  };
  return files;
}

using Hashes = std::map<std::string, std::string>;

Hashes PlayerHashes(const std::filesystem::path& install) {
  Hashes hashes;
  for (const auto& [name, content] : PlayerData()) {
    std::string error;
    hashes[name] = Sha256FileHex(install / PathFromUtf8(name), error);
  }
  return hashes;
}

bool SameHashes(const Hashes& before, const Hashes& after) {
  return before == after && std::none_of(before.begin(), before.end(), [](const auto& item) {
           return item.second.empty();
         });
}

void WritePlayerData(const std::filesystem::path& install) {
  for (const auto& [name, content] : PlayerData()) {
    WriteFile(install / PathFromUtf8(name), content);
  }
}

bool PlayerDataIntact(const std::filesystem::path& install) {
  for (const auto& [name, content] : PlayerData()) {
    if (ReadFile(install / PathFromUtf8(name)) != content) {
      return false;
    }
  }
  return true;
}

void TestSameVersionReplacement() {
  std::printf("same-version replacement\n");
  TempDir temp;
  UpdateJob job;
  const std::filesystem::path install = MakeJob(job, temp.path, "app.exe\nrelease-version.txt\n");
  job.restart_executable = install / "app.exe";
  WriteFile(install / "app.exe", "DEVELOPMENT_BUILD");
  WriteFile(install / "release-version.txt", "0.6.0");
  WritePlayerData(install);
  WriteFile(install / "notes.txt", "keep me");
  WriteFile(job.staging_dir / "app.exe", "PUBLIC_RELEASE");
  WriteFile(job.staging_dir / "release-version.txt", "0.6.0");

  const InstallOutcome outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kSuccess);
  CHECK(ReadFile(install / "app.exe") == "PUBLIC_RELEASE");
  CHECK(ReadFile(install / "release-version.txt") == "0.6.0");
  CHECK(PlayerDataIntact(install));
  CHECK(ReadFile(install / "notes.txt") == "keep me");
}

void TestRollback(bool had_manifest) {
  std::printf("install and rollback\n");
  TempDir temp;
  UpdateJob job;
  const std::filesystem::path install = MakeJob(job, temp.path, "");
  const std::filesystem::path staging = job.staging_dir;
  const std::filesystem::path manifest = job.manifest_file;
  WriteFile(install / "catherine_full_body.exe", "old launcher");
  WriteFile(install / "rexruntime.dll", "old runtime");
  WritePlayerData(install);
  WriteFile(install / "custom-notes.txt", "keep me");
  if (had_manifest) {
    WriteFile(install / "recomplauncher.json", "old manifest");
  }

  auto stage = [&] {
    WriteFile(staging / "catherine_full_body.exe", "new launcher");
    WriteFile(staging / "trg-updater.exe", "new helper");
    WriteFile(staging / "recomplauncher.json", "new manifest");
    WriteFile(staging / "rexruntime.dll", "new runtime");
    WriteFile(staging / "assets" / "new" / "data.png", "new nested file");
    WriteFile(manifest, "catherine_full_body.exe\nrecomplauncher.json\ntrg-updater.exe\nrexruntime.dll\nassets/new/data.png\n");
  };
  stage();

  int replacements = 0;
  InstallOptions fail;
  fail.replace = [&replacements](const std::filesystem::path& from, const std::filesystem::path& to) {
    ++replacements;
    if (replacements == 4) {
      return false;
    }
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    return !ec;
  };
  InstallOutcome failed = InstallFiles(job, fail, false);
  CHECK(failed.status == InstallStatus::kInstallFailedRolledBack);
  CHECK(ReadFile(install / "catherine_full_body.exe") == "old launcher");
  CHECK(!std::filesystem::exists(install / "trg-updater.exe"));
  CHECK(had_manifest ? ReadFile(install / "recomplauncher.json") == "old manifest"
                     : !std::filesystem::exists(install / "recomplauncher.json"));
  CHECK(ReadFile(install / "rexruntime.dll") == "old runtime");
  CHECK(PlayerDataIntact(install));
  CHECK(ReadFile(install / "custom-notes.txt") == "keep me");
  CHECK(!std::filesystem::exists(staging) && !std::filesystem::exists(job.backup_dir));

  stage();
  replacements = 0;
  const InstallOutcome success = InstallFiles(job, {}, false);
  CHECK(success.status == InstallStatus::kSuccess);
  CHECK(ReadFile(install / "catherine_full_body.exe") == "new launcher");
  CHECK(ReadFile(install / "trg-updater.exe") == "new helper");
  CHECK(ReadFile(install / "recomplauncher.json") == "new manifest");
  CHECK(ReadFile(install / "rexruntime.dll") == "new runtime");
  CHECK(ReadFile(install / "assets" / "new" / "data.png") == "new nested file");
  CHECK(PlayerDataIntact(install));
  CHECK(ReadFile(install / "custom-notes.txt") == "keep me");
  CHECK(!std::filesystem::exists(staging) && !std::filesystem::exists(job.backup_dir));
}

std::string ProjectVersion() {
  const std::string cmake = ReadFile(std::string(CFB_SOURCE_DIR) + "/CMakeLists.txt");
  const std::string key = "set(CFB_PORT_VERSION \"";
  const size_t at = cmake.find(key);
  if (at == std::string::npos) {
    return {};
  }
  const size_t begin = at + key.size();
  return cmake.substr(begin, cmake.find('"', begin) - begin);
}

void TestPackagingNames() {
  std::printf("packaging names\n");
  const std::string config = ReadFile(std::string(CFB_UPDATER_SRC_DIR) + "/update_config.cpp");
  const std::string package = ReadFile(std::string(CFB_SOURCE_DIR) + "/tools/package.ps1");
  const std::string release_tools = ReadFile(std::string(CFB_SOURCE_DIR) + "/tools/_release.ps1");
  const std::string release_check = ReadFile(std::string(CFB_SOURCE_DIR) + "/tools/check-release-folder.ps1");
  CHECK(config.find("https://api.github.com/repos/saulob/catherine-full-body-pc/releases/latest") != std::string::npos);
  CHECK(config.find("https://github.com/saulob/catherine-full-body-pc/releases/download/") != std::string::npos);
  CHECK(config.find("\"CatherineFullBodyPC-v\" + core_version + \"-windows-x64\"") != std::string::npos);
  CHECK(config.find("ReleasePackageName(version.CoreString()) + \".zip\"") != std::string::npos);
  CHECK(config.find("ReleasePackageName(version.CoreString()) + \".zip.sha256\"") != std::string::npos);
  CHECK(release_tools.find("$script:ReleasePrefix = 'CatherineFullBodyPC'") != std::string::npos);
  CHECK(release_tools.find("-windows-x64\"") != std::string::npos);
  CHECK(release_tools.find("set\\(CFB_PORT_VERSION") != std::string::npos);
  // tests/release_check_tests.ps1 proves a release without the helper is refused; this pins the one shared name.
  CHECK(release_tools.find("$script:UpdaterHelper = 'trg-updater.exe'") != std::string::npos);
  CHECK(package.find("Copy-Item -LiteralPath $helperBuilt $stage") != std::string::npos);
  CHECK(package.find("$helperBuilt = Join-Path $buildDir \"bin\\$script:UpdaterHelper\"") != std::string::npos);
  CHECK(release_check.find("$RootFiles = @($script:ReleaseExe, $script:UpdaterHelper,") != std::string::npos);
  CHECK(package.find(".zip.sha256") != std::string::npos);
  CHECK(!ProjectVersion().empty());
}

void SetEnvironment(const char* name, const std::string& value) {
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  if (value.empty()) {
    unsetenv(name);
  } else {
    setenv(name, value.c_str(), 1);
  }
#endif
}

class ScopedEnvironment {
 public:
  ScopedEnvironment(const char* name, const std::string& value) : name_(name) {
    const char* old = std::getenv(name);
    had_ = old != nullptr;
    old_ = old ? old : "";
    SetEnvironment(name_, value);
  }
  ~ScopedEnvironment() { SetEnvironment(name_, had_ ? old_ : std::string()); }
  ScopedEnvironment(const ScopedEnvironment&) = delete;
  ScopedEnvironment& operator=(const ScopedEnvironment&) = delete;

 private:
  const char* name_;
  bool had_ = false;
  std::string old_;
};

#if !defined(_WIN32)
// The updater refuses folders other users can write to, whatever the umask made of a new folder.
std::filesystem::path PrivateFolder(const std::filesystem::path& path) {
  std::filesystem::create_directories(path);
  std::filesystem::permissions(path, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace);
  return std::filesystem::canonical(path);
}

std::string FakeAppImage(const std::string& payload) {
  std::string bytes = std::string("\x7f" "ELF\x02\x01\x01\x00", 8) + std::string("AI\x02", 3);
  bytes.resize(64, '\0');
  return bytes + payload;
}

void WriteFakeAppImage(const std::filesystem::path& path, const std::string& payload, mode_t mode) {
  WriteFile(path, FakeAppImage(payload));
  chmod(path.c_str(), mode);
}

mode_t FileMode(const std::filesystem::path& path, int* stat_errno = nullptr) {
  struct stat status {};
  if (stat(path.c_str(), &status) != 0) {
    if (stat_errno) {
      *stat_errno = errno;
    }
    return 0;
  }
  if (stat_errno) {
    *stat_errno = 0;
  }
  return status.st_mode & 07777;
}

std::string DescribeFakePayload(const std::string& bytes) {
  if (bytes.size() >= 64 && bytes.compare(0, 4, "\x7f" "ELF") == 0 && bytes.compare(8, 3, "AI\x02") == 0) {
    return bytes.substr(64);
  }
  return "<non-fake:" + std::to_string(bytes.size()) + "B>";
}

std::string UnexpectedFiles(const std::filesystem::path& folder, const std::vector<std::string>& expected) {
  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(folder)) {
    names.push_back(Utf8Path(entry.path().filename()));
  }
  std::sort(names.begin(), names.end());
  std::string out;
  for (const std::string& name : names) {
    if (std::find(expected.begin(), expected.end(), name) == expected.end()) {
      if (!out.empty()) {
        out += ", ";
      }
      out += name;
    }
  }
  return out.empty() ? std::string("<none>") : out;
}

// Only the AppImage, the player's own files and nothing the swap left behind.
bool OnlyExpectedFiles(const std::filesystem::path& folder, const std::vector<std::string>& expected) {
  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(folder)) {
    names.push_back(Utf8Path(entry.path().filename()));
  }
  std::sort(names.begin(), names.end());
  std::vector<std::string> wanted = expected;
  std::sort(wanted.begin(), wanted.end());
  return names == wanted;
}
#endif

void TestConfig() {
  std::printf("Catherine update configuration\n");
  TempDir temp;
  const std::filesystem::path release = temp.path / "release";
  WriteFile(release / "catherine_full_body.exe", "launcher");
  WriteFile(release / "trg-updater.exe", "helper");

#if !defined(_WIN32)
  const ScopedEnvironment no_appimage("APPIMAGE", "");
  const ScopedEnvironment no_mount("APPDIR", "");
#endif
  const UpdateConfig config = cfb::MakeUpdateConfig(release);
  CHECK(config.current_version == CFB_PORT_VERSION);
  CHECK(config.current_version == ProjectVersion());
  CHECK(ParseVersion(config.current_version).has_value());
  CHECK(config.releases_url == "https://api.github.com/repos/saulob/catherine-full-body-pc/releases/latest");
  CHECK(config.download_url_prefix == "https://github.com/saulob/catherine-full-body-pc/releases/download/");
  const auto next = ParseVersion("0.1.1");
  CHECK(next.has_value());
  CHECK(cfb::ReleasePackageName("0.1.1") == "CatherineFullBodyPC-v0.1.1-windows-x64");
  CHECK(cfb::ReleaseAppImageName("0.1.1") == "CatherineFullBodyPC-v0.1.1-x86_64.AppImage");
#if defined(_WIN32)
  CHECK(config.package_kind == UpdatePackageKind::kZip);
  if (next) {
    CHECK(config.asset_name(*next) == "CatherineFullBodyPC-v0.1.1-windows-x64.zip");
    CHECK(config.checksum_asset_name(*next) == "CatherineFullBodyPC-v0.1.1-windows-x64.zip.sha256");
  }
  CHECK(config.restart_executable == release / "catherine_full_body.exe");
#else
  CHECK(config.package_kind == UpdatePackageKind::kAppImage);
  if (next) {
    CHECK(config.asset_name(*next) == "CatherineFullBodyPC-v0.1.1-x86_64.AppImage");
    CHECK(config.checksum_asset_name(*next) == "CatherineFullBodyPC-v0.1.1-x86_64.AppImage.sha256");
  }
#endif
  CHECK(!config.release_json_override && !config.sha256_override && !config.url_filter);
  // The shipped configuration ignores the environment: synthetic updates exist only in cfb-updater-ui.
  const std::pair<const char*, const char*> synthetic[] = {{"CFB_UPDATE_TEST", "1"},
                                                           {"CFB_UPDATE_TEST_CURRENT_VERSION", "0.0.1"},
                                                           {"CFB_UPDATE_TEST_RELEASE_JSON", "release.json"},
                                                           {"CFB_UPDATE_TEST_ASSET_SHA256", "00"}};
  for (const auto& [name, value] : synthetic) {
    SetEnvironment(name, value);
  }
  const UpdateConfig hostile = cfb::MakeUpdateConfig(release);
  for (const auto& [name, value] : synthetic) {
    SetEnvironment(name, "");
  }
  CHECK(hostile.current_version == CFB_PORT_VERSION && !hostile.release_json_override && !hostile.sha256_override);
  CHECK(std::count(config.restart_arguments.begin(), config.restart_arguments.end(), "--launcher") == 1);
  CHECK(std::find(config.restart_arguments.begin(), config.restart_arguments.end(), "--cfb-skip-launcher") ==
        config.restart_arguments.end());
  CHECK(std::find(config.restart_arguments.begin(), config.restart_arguments.end(), "--cfb-game") ==
        config.restart_arguments.end());

#if defined(_WIN32)
  const auto required = [&](const char* name) {
    return std::find(config.required_staged_files.begin(), config.required_staged_files.end(), name) !=
           config.required_staged_files.end();
  };
  CHECK(required("catherine_full_body.exe") && required("trg-updater.exe") && required("SDL3.dll") &&
        required("libc++.dll") && required("assets/launcher/header-art.png") && required("README.txt"));
  for (const std::string& name : config.required_staged_files) {
    CHECK(IsSafeRelativePath(name) && !IsProtectedRelativePath(name));
  }
  CHECK(config.install_supported && config.install_unsupported_reason.empty());

  const std::filesystem::path no_helper = temp.path / "no-helper";
  WriteFile(no_helper / "catherine_full_body.exe", "launcher");
  const UpdateConfig without_helper = cfb::MakeUpdateConfig(no_helper);
  CHECK(!without_helper.install_supported && !without_helper.install_unsupported_reason.empty());

  const std::filesystem::path build_tree = temp.path / "build" / "cmake" / "clang64" / "bin";
  WriteFile(build_tree / "catherine_full_body.exe", "dev");
  WriteFile(build_tree / "trg-updater.exe", "dev helper");
  CHECK(cfb::IsDevelopmentInstallDir(build_tree));
  const UpdateConfig development = cfb::MakeUpdateConfig(build_tree);
  CHECK(!development.install_supported);
  CHECK(development.install_unsupported_reason.find("development build") != std::string::npos);

  const std::filesystem::path checkout = temp.path / "checkout";
  WriteFile(checkout / "trg-updater.exe", "helper");
  WriteFile(checkout / "CMakeLists.txt", "project(x)");
  CHECK(cfb::IsDevelopmentInstallDir(checkout) && !cfb::MakeUpdateConfig(checkout).install_supported);
  const std::filesystem::path repository = temp.path / "repository";
  WriteFile(repository / "trg-updater.exe", "helper");
  WriteFile(repository / ".git" / "HEAD", "ref");
  CHECK(cfb::IsDevelopmentInstallDir(repository) && !cfb::MakeUpdateConfig(repository).install_supported);
  CHECK(!cfb::IsDevelopmentInstallDir(release));
#else
  // Without $APPIMAGE (a plain build or an extracted AppImage) there is nothing the updater may replace.
  CHECK(!config.install_supported && config.appimage_path.empty() && config.restart_executable.empty());
  CHECK(config.install_unsupported_reason.find("AppImage") != std::string::npos);
  CHECK(config.required_staged_files.empty());

  const std::filesystem::path apps = PrivateFolder(temp.path / "apps");
  const std::filesystem::path appimage = apps / "CatherineFullBodyPC.AppImage";
  WriteFakeAppImage(appimage, "installed", 0755);
  {
    const ScopedEnvironment set("APPIMAGE", Utf8Path(appimage));
    const UpdateConfig packaged = cfb::MakeUpdateConfig(release);
    CHECK(packaged.install_supported && packaged.install_unsupported_reason.empty());
    CHECK(packaged.appimage_path == appimage && packaged.restart_executable == appimage);
  }
  {
    std::filesystem::create_symlink(appimage, temp.path / "linked.AppImage");
    const ScopedEnvironment set("APPIMAGE", Utf8Path(temp.path / "linked.AppImage"));
    const UpdateConfig linked = cfb::MakeUpdateConfig(release);
    CHECK(linked.install_supported && linked.appimage_path == appimage);
  }
  {
    const ScopedEnvironment set("APPIMAGE", "CatherineFullBodyPC.AppImage");
    CHECK(!cfb::MakeUpdateConfig(release).install_supported);
  }
  {
    WriteFile(apps / "plain-program", "#!/bin/sh\n");
    const ScopedEnvironment set("APPIMAGE", Utf8Path(apps / "plain-program"));
    CHECK(!cfb::MakeUpdateConfig(release).install_supported);
  }
  {
    const ScopedEnvironment set("APPIMAGE", Utf8Path(appimage));
    const ScopedEnvironment mount("APPDIR", Utf8Path(apps));
    const UpdateConfig mounted = cfb::MakeUpdateConfig(release);
    CHECK(!mounted.install_supported && mounted.appimage_path.empty());
  }
#endif
}

#if !defined(_WIN32)
const char kAppImageName[] = "CatherineFullBodyPC.AppImage";
const char kAppImageJournal[] = ".CatherineFullBodyPC.AppImage.trg-update.pending";

struct AppImageFolder {
  explicit AppImageFolder(const std::filesystem::path& root)
      : apps(PrivateFolder(root / "apps")), appimage(apps / kAppImageName), downloads(PrivateFolder(root / "dl")) {
    WriteFakeAppImage(appimage, "installed", 0750);
    WriteFile(apps / "game" / "eboot.bin", "game image");
    WriteFile(apps / "user" / "savedata" / "slot0.dat", "save");
    WriteFile(apps / "logs" / "session.log", "log");
  }
  bool PlayerDataIntact() const {
    return ReadFile(apps / "game" / "eboot.bin") == "game image" &&
           ReadFile(apps / "user" / "savedata" / "slot0.dat") == "save" &&
           ReadFile(apps / "logs" / "session.log") == "log";
  }
  bool Clean() const { return OnlyExpectedFiles(apps, {kAppImageName, "game", "user", "logs"}); }
  std::string Leftovers() const { return UnexpectedFiles(apps, {kAppImageName, "game", "user", "logs"}); }
  std::filesystem::path Download(const std::string& payload) const {
    const std::filesystem::path path = downloads / ("update-" + payload + ".AppImage");
    WriteFakeAppImage(path, payload, 0644);
    return path;
  }
  void Journal(const std::string& temporary, const std::string& backup, const char* state) const {
    WriteFile(apps / kAppImageJournal, std::string("appimage=") + kAppImageName + "\ntemporary=" + temporary +
                                           "\nbackup=" + backup + "\nstate=" + state + "\n");
  }

  std::filesystem::path apps;
  std::filesystem::path appimage;
  std::filesystem::path downloads;
};

void CheckAppImageState(const AppImageFolder& folder, const char* expected_payload, mode_t expected_mode,
                        bool expect_clean, const char* step, bool op_ok, const std::string& op_error, int op_errno) {
  const std::string actual = ReadFile(folder.appimage);
  const std::string expected = FakeAppImage(expected_payload);
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL %s: content expected='%s' found='%s' (op_ok=%d error='%s' errno=%d)\n", step,
                expected_payload, DescribeFakePayload(actual).c_str(), int(op_ok), op_error.c_str(), op_errno);
  }
  int mode_errno = 0;
  const mode_t mode = FileMode(folder.appimage, &mode_errno);
  ++g_checks;
  if (mode != expected_mode) {
    ++g_failures;
    std::printf("  FAIL %s: mode expected=0%04o found=0%04o (stat_errno=%d op_ok=%d error='%s')\n", step,
                unsigned(expected_mode), unsigned(mode), mode_errno, int(op_ok), op_error.c_str());
  }
  if (expect_clean) {
    ++g_checks;
    if (!folder.Clean()) {
      ++g_failures;
      std::printf("  FAIL %s: leftover files=[%s] (op_ok=%d error='%s')\n", step, folder.Leftovers().c_str(),
                  int(op_ok), op_error.c_str());
    }
  }
}

void TestAppImageSwap() {
  std::printf("AppImage replacement\n");
  TempDir temp;
  const AppImageFolder folder(temp.path);
  CHECK(IsAppImageFile(folder.appimage));
  CHECK(!IsAppImageFile(folder.apps / "game" / "eboot.bin"));
  std::string reason;
  CHECK(AppImageReplaceable(folder.appimage, reason) && reason.empty());

  const std::filesystem::path update = folder.Download("update");
  AppImageSwap swap;
  std::string error;
  errno = 0;
  const bool swapped = SwapAppImage(update, folder.appimage, swap, error);
  const int swap_errno = errno;
  CHECK(swapped);
  CheckAppImageState(folder, "update", 0750, false, "replacement-swap", swapped, error, swap_errno);
  {
    AppImageSwap second;
    CHECK(!SwapAppImage(folder.Download("racing"), folder.appimage, second, error));
    CHECK(error.find("already running") != std::string::npos);
  }
  errno = 0;
  const bool committed = FinishAppImageSwap(swap, true, error);
  const int commit_errno = errno;
  CHECK(committed);
  CheckAppImageState(folder, "update", 0750, true, "replacement-commit", committed, error, commit_errno);
  CHECK(folder.PlayerDataIntact());
  CHECK(ReadFile(update) == FakeAppImage("update"));

  std::printf("AppImage rollback\n");
  errno = 0;
  CHECK(chmod(folder.appimage.c_str(), 0700) == 0);
  errno = 0;
  const bool broken_swapped = SwapAppImage(folder.Download("broken"), folder.appimage, swap, error);
  const int broken_errno = errno;
  CHECK(broken_swapped);
  CheckAppImageState(folder, "broken", 0700, false, "rollback-swap", broken_swapped, error, broken_errno);
  errno = 0;
  const bool rolled_back = FinishAppImageSwap(swap, false, error);
  const int rollback_errno = errno;
  CHECK(rolled_back);
  CheckAppImageState(folder, "update", 0700, true, "rollback-finish", rolled_back, error, rollback_errno);
  CHECK(folder.PlayerDataIntact());
  CHECK(!FinishAppImageSwap(swap, true, error));

  std::printf("AppImage downloads that are refused\n");
  const std::filesystem::path plain = folder.downloads / "plain.AppImage";
  WriteFile(plain, "not an AppImage");
  CHECK(!SwapAppImage(plain, folder.appimage, swap, error) && !error.empty());
  CHECK(!SwapAppImage(folder.appimage, folder.appimage, swap, error));
  CHECK(!SwapAppImage(folder.downloads / "missing.AppImage", folder.appimage, swap, error));
  CheckAppImageState(folder, "update", 0700, true, "refused-downloads", false, error, 0);
}

void TestAppImagePermissions() {
  std::printf("AppImage permissions and S_IWOTH stripping\n");
  {
    TempDir temp;
    const AppImageFolder folder(temp.path);
    AppImageSwap swap;
    std::string error;
    CHECK(chmod(folder.appimage.c_str(), 0777) == 0);
    errno = 0;
    const bool swapped = SwapAppImage(folder.Download("world-write"), folder.appimage, swap, error);
    const int swap_errno = errno;
    CHECK(swapped);
    CheckAppImageState(folder, "world-write", 0775, false, "strip-iwoth-swap", swapped, error, swap_errno);
    errno = 0;
    const bool committed = FinishAppImageSwap(swap, true, error);
    const int commit_errno = errno;
    CHECK(committed);
    CheckAppImageState(folder, "world-write", 0775, true, "strip-iwoth-commit", committed, error, commit_errno);
    CHECK(folder.PlayerDataIntact());
  }
  {
    TempDir temp;
    const AppImageFolder folder(temp.path);
    AppImageSwap swap;
    std::string error;
    CHECK(chmod(folder.appimage.c_str(), 0777) == 0);
    const bool swapped = SwapAppImage(folder.Download("world-write-rollback"), folder.appimage, swap, error);
    CHECK(swapped);
    CheckAppImageState(folder, "world-write-rollback", 0775, false, "strip-iwoth-rollback-swap", swapped, error, 0);
    const bool rolled_back = FinishAppImageSwap(swap, false, error);
    CHECK(rolled_back);
    CHECK(ReadFile(folder.appimage) == FakeAppImage("installed"));
    CHECK(folder.Clean() && folder.PlayerDataIntact());
  }
  {
    TempDir temp;
    const AppImageFolder folder(temp.path);
    AppImageSwap swap;
    std::string error;
    CHECK(chmod(folder.appimage.c_str(), 0644) == 0);
    const bool swapped = SwapAppImage(folder.Download("add-exec"), folder.appimage, swap, error);
    CHECK(swapped);
    CheckAppImageState(folder, "add-exec", 0744, false, "preserve-exec-swap", swapped, error, 0);
    const bool committed = FinishAppImageSwap(swap, true, error);
    CHECK(committed);
    CheckAppImageState(folder, "add-exec", 0744, true, "preserve-exec-commit", committed, error, 0);
    CHECK(folder.PlayerDataIntact());
  }
}

void TestAppImageRefusals() {
  std::printf("AppImage paths that are refused\n");
  TempDir temp;
  const AppImageFolder folder(temp.path);
  const std::filesystem::path update = folder.Download("update");
  const std::string installed = ReadFile(folder.appimage);
  AppImageSwap swap;
  std::string error;

  const std::filesystem::path link = folder.downloads / "link.AppImage";
  std::filesystem::create_symlink(folder.appimage, link);
  CHECK(!AppImageReplaceable(link, error) && !error.empty());
  CHECK(!SwapAppImage(update, link, swap, error));
  CHECK(!AppImageReplaceable(folder.apps / ".." / "apps" / kAppImageName, error));
  CHECK(!AppImageReplaceable(std::filesystem::path("apps") / kAppImageName, error));
  CHECK(!AppImageReplaceable(folder.apps / "game", error));
  std::filesystem::create_symlink(folder.apps, temp.path / "linked-apps");
  CHECK(!SwapAppImage(update, temp.path / "linked-apps" / kAppImageName, swap, error));

  // A journal planted as a link must not redirect the journal's writes.
  std::filesystem::create_symlink(folder.apps / "user" / "savedata" / "slot0.dat", folder.apps / kAppImageJournal);
  CHECK(!SwapAppImage(update, folder.appimage, swap, error));
  std::filesystem::remove(folder.apps / kAppImageJournal);

  {
    const ScopedEnvironment mount("APPDIR", Utf8Path(folder.apps));
    CHECK(!AppImageReplaceable(folder.appimage, error));
    CHECK(error.find("mount") != std::string::npos);
    CHECK(!SwapAppImage(update, folder.appimage, swap, error));
  }

  const std::filesystem::path shared = PrivateFolder(temp.path / "shared");
  WriteFakeAppImage(shared / kAppImageName, "installed", 0755);
  std::filesystem::permissions(shared, std::filesystem::perms::all, std::filesystem::perm_options::replace);
  CHECK(!AppImageReplaceable(shared / kAppImageName, error));
  CHECK(error.find("shared") != std::string::npos);
  CHECK(!SwapAppImage(update, shared / kAppImageName, swap, error));
  CHECK(ReadFile(shared / kAppImageName) == installed);
  std::filesystem::permissions(shared, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace);

  {
    const int held = open((folder.apps / kAppImageJournal).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    CHECK(held >= 0 && flock(held, LOCK_EX | LOCK_NB) == 0);
    CHECK(!SwapAppImage(update, folder.appimage, swap, error));
    CHECK(error.find("already running") != std::string::npos);
    CHECK(RecoverAppImageSwap(folder.appimage, error));
    CHECK(std::filesystem::exists(folder.apps / kAppImageJournal));
    if (held >= 0) {
      close(held);
    }
    CHECK(RecoverAppImageSwap(folder.appimage, error));
  }
  CHECK(ReadFile(folder.appimage) == installed);
  CHECK(folder.Clean() && folder.PlayerDataIntact());
}

void TestAppImageRecovery() {
  std::printf("interrupted AppImage replacement\n");
  TempDir temp;
  const AppImageFolder folder(temp.path);
  const std::string installed = ReadFile(folder.appimage);
  const std::string temporary = std::string(".") + kAppImageName + ".trg-update-7-0.tmp";
  const std::string backup = std::string(".") + kAppImageName + ".trg-update-7-0.backup";
  std::string error;

  CHECK(RecoverAppImageSwap(folder.appimage, error));

  WriteFile(folder.apps / temporary, FakeAppImage("half written"));
  folder.Journal(temporary, backup, "copy");
  CHECK(RecoverAppImageSwap(folder.appimage, error));
  CHECK(ReadFile(folder.appimage) == installed && folder.Clean());

  WriteFile(folder.apps / backup, installed);
  WriteFakeAppImage(folder.appimage, "replaced", 0755);
  folder.Journal(temporary, backup, "replaced");
  CHECK(RecoverAppImageSwap(folder.appimage, error));
  CHECK(ReadFile(folder.appimage) == FakeAppImage("replaced") && folder.Clean());

  WriteFile(folder.apps / backup, installed);
  std::filesystem::remove(folder.appimage);
  folder.Journal(temporary, backup, "backup");
  CHECK(RecoverAppImageSwap(folder.appimage, error));
  CHECK(ReadFile(folder.appimage) == installed && folder.Clean());

  WriteFile(folder.apps / temporary, FakeAppImage("left over"));
  folder.Journal(temporary, backup, "copy");
  AppImageSwap swap;
  CHECK(SwapAppImage(folder.Download("next"), folder.appimage, swap, error));
  CHECK(FinishAppImageSwap(swap, true, error));
  CHECK(ReadFile(folder.appimage) == FakeAppImage("next") && folder.Clean());

  for (const auto& [bad_temporary, bad_backup] : std::vector<std::pair<std::string, std::string>>{
           {"../user/savedata/slot0.dat", backup},
           {temporary, "game/eboot.bin"},
           {kAppImageName, backup},
           {temporary, std::string(".") + kAppImageName + ".trg-update-/../../x.backup"}}) {
    folder.Journal(bad_temporary, bad_backup, "copy");
    CHECK(!RecoverAppImageSwap(folder.appimage, error) && !error.empty());
    CHECK(!SwapAppImage(folder.Download("refused"), folder.appimage, swap, error));
    CHECK(ReadFile(folder.appimage) == FakeAppImage("next") && folder.PlayerDataIntact());
  }
  std::filesystem::remove(folder.apps / kAppImageJournal);
  CHECK(folder.Clean());
}

// The restart marker with the type 2 magic in the ELF identification padding, which the kernel ignores.
std::string RunnableAppImage() {
  std::string program = ReadFile(CFB_MARKER_EXE);
  if (program.size() > 16) {
    program.replace(8, 3, std::string("AI\x02", 3));
  }
  return program;
}

std::string WaitForRecord(const std::filesystem::path& record) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (std::chrono::steady_clock::now() < deadline) {
    const std::string text = ReadFile(record);
    if (text.find("done=1") != std::string::npos) {
      return text;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return {};
}

// The production update from download to restart, then a rollback when the new AppImage cannot start and a process
// killed between the replacement and its commit. Only the restart marker is ever run.
void TestAppImageUpdateEndToEnd() {
  std::printf("AppImage update from download to restart\n");
  TempDir temp;
  const AppImageFolder folder(temp.path);
  const std::string update_bytes = RunnableAppImage();
  const std::filesystem::path update = folder.downloads / "update.AppImage";
  WriteFile(update, update_bytes);
  chmod(update.c_str(), 0644);
  const std::filesystem::path record = folder.downloads / "restarted.txt";
  const std::vector<std::string> arguments = {Utf8Path(record), "--launcher"};
  std::string error;
  {
    const ScopedEnvironment test("CFB_UPDATE_TEST", "1");
    const ScopedEnvironment json("CFB_UPDATE_TEST_RELEASE_JSON", "release.json");
    const ScopedEnvironment appimage("APPIMAGE", Utf8Path(folder.appimage));
    const ScopedEnvironment mount("APPDIR", Utf8Path(temp.path / "mount"));
    const ScopedEnvironment argv0("ARGV0", "old");
    const ScopedEnvironment owd("OWD", "/");
    CHECK(ApplyAppImageUpdate(update, folder.appimage, arguments, error) && error.empty());
  }
  const std::string restarted = WaitForRecord(record);
  CHECK(!restarted.empty());
  CHECK(restarted.find("argc=3\narg1=" + Utf8Path(record) + "\narg2=--launcher\n") == 0);
  CHECK(restarted.find("self=" + Utf8Path(folder.appimage) + "\n") != std::string::npos);
  CHECK(restarted.find("cwd=" + Utf8Path(folder.apps) + "\n") != std::string::npos);
  CHECK(restarted.find("=present") == std::string::npos);
  CHECK(ReadFile(folder.appimage) == update_bytes && FileMode(folder.appimage) == 0750);
  CHECK(folder.Clean() && folder.PlayerDataIntact());

  const std::filesystem::path unstartable = folder.downloads / "unstartable.AppImage";
  WriteFakeAppImage(unstartable, "no program here", 0644);
  CHECK(!ApplyAppImageUpdate(unstartable, folder.appimage, arguments, error) && !error.empty());
  CHECK(ReadFile(folder.appimage) == update_bytes && FileMode(folder.appimage) == 0750);
  CHECK(folder.Clean() && folder.PlayerDataIntact());

  const std::filesystem::path next = folder.Download("next");
  const pid_t child = fork();
  if (child == 0) {
    alarm(60);
    AppImageSwap swap;
    std::string child_error;
    if (SwapAppImage(next, folder.appimage, swap, child_error)) {
      raise(SIGKILL);
    }
    _exit(3);
  }
  int status = 0;
  CHECK(child > 0 && waitpid(child, &status, 0) == child);
  CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
  CHECK(std::filesystem::exists(folder.apps / kAppImageJournal) && !folder.Clean());
  CHECK(RecoverAppImageSwap(folder.appimage, error));
  CHECK(ReadFile(folder.appimage) == FakeAppImage("next"));
  CHECK(folder.Clean() && folder.PlayerDataIntact());
}
#endif

using FileList = std::vector<std::pair<std::string, std::string>>;

std::string FileHash(const std::string& bytes) {
  std::uint64_t hash = 14695981039346656037ull;
  for (const unsigned char c : bytes) {
    hash ^= c;
    hash *= 1099511628211ull;
  }
  char text[17];
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(hash));
  return text;
}

void WriteFiles(const std::filesystem::path& root, const FileList& files) {
  for (const auto& [name, content] : files) {
    WriteFile(root / PathFromUtf8(name), content);
  }
}

bool FilesIntact(const std::filesystem::path& root, const FileList& files) {
  for (const auto& [name, content] : files) {
    const std::string now = ReadFile(root / PathFromUtf8(name));
    if (now != content || FileHash(now) != FileHash(content)) {
      return false;
    }
  }
  return true;
}

// The production configuration's package layout through the production extraction, validation and transaction: a
// synthetic 0.1.1 package over a 0.1.0 installation holding every kind of player data.
void TestUpdateEndToEnd(bool fail_midway) {
  std::printf(fail_midway ? "synthetic 0.1.1 update: failure rolls back\n" : "synthetic 0.1.1 update: success\n");
  TempDir temp;
  const std::filesystem::path install = temp.path / "install dir";
  const std::filesystem::path workspace = MakeWorkspace();
  // The ZIP is the Windows package; on Linux the configuration names the AppImage and no staged files.
  const std::vector<std::string> required = {"catherine_full_body.exe", "trg-updater.exe", "SDL3.dll", "libc++.dll",
                                             "libwinpthread-1.dll", "README.txt", "LICENSE.txt",
                                             "assets/launcher/header-art.png", "assets/launcher/sponsor-heart.png"};
#if defined(_WIN32)
  CHECK(cfb::MakeUpdateConfig(install).required_staged_files == required);
#endif

  FileList old_files = {{"avcodec-62.dll", "old codec"}};
  FileList new_files = {{"avcodec-63.dll", "new codec"}, {"licenses/NEW.txt", "new licence"}};
  for (const std::string& name : required) {
    old_files.emplace_back(name, "old " + name);
    new_files.emplace_back(name, "new " + name);
  }
  WriteFiles(install, old_files);
  WriteFiles(install, PlayerData());
  const std::string wrapper = "CatherineFullBodyPC-v0.1.1-windows-x64/";
  std::vector<std::pair<std::string, std::string>> entries;
  for (const auto& [name, content] : new_files) {
    entries.emplace_back(wrapper + name, content);
  }
  const std::filesystem::path archive = workspace / "update.zip";
  WriteFile(archive, MakeZip(entries));

  std::string error;
  const std::filesystem::path staging = workspace / "staging";
  CHECK(ExtractZip(archive, staging, {}, error));
  std::filesystem::path root;
  CHECK(ResolveStagingRoot(staging, required, root, error));
  CHECK(ValidateStaging(root, required, error));
  const std::vector<std::string> listed = ListStagingFiles(root, error);
  CHECK(error.empty() && listed.size() == new_files.size());
  std::string manifest_text;
  for (const std::string& name : listed) {
    manifest_text += name + "\n";
  }
  WriteFile(workspace / "manifest.txt", manifest_text);

  UpdateJob job;
  job.parent_pid = 1234;
  job.install_dir = install;
  job.staging_dir = root;
  job.backup_dir = workspace / "backup";
  job.manifest_file = workspace / "manifest.txt";
  job.restart_executable = install / "catherine_full_body.exe";
  job.restart_arguments = {"--launcher"};
  job.log_file = workspace / "updater.log";

  if (fail_midway) {
    int replacements = 0;
    InstallOptions fail;
    fail.replace = [&replacements](const std::filesystem::path& from, const std::filesystem::path& to) {
      if (++replacements == 6) {
        return false;
      }
      std::error_code ec;
      std::filesystem::rename(from, to, ec);
      return !ec;
    };
    const InstallOutcome failed = InstallFiles(job, fail, false);
    CHECK(failed.status == InstallStatus::kInstallFailedRolledBack);
    CHECK(FilesIntact(install, old_files));
    CHECK(!std::filesystem::exists(install / "avcodec-63.dll"));
    CHECK(!std::filesystem::exists(install / "licenses" / "NEW.txt"));
  } else {
    const InstallOutcome done = InstallFiles(job, {}, false);
    CHECK(done.status == InstallStatus::kSuccess);
    CHECK(FilesIntact(install, new_files));
    CHECK(ReadFile(install / "trg-updater.exe") == "new trg-updater.exe");
  }
  CHECK(FilesIntact(install, PlayerData()));
  CHECK(!std::filesystem::exists(job.backup_dir));
}

bool HasLeftovers(const std::filesystem::path& install) {
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(install, ec), end; !ec && it != end; it.increment(ec)) {
    if (Utf8Path(it->path().filename()).starts_with(".trg-update-")) {
      return true;
    }
  }
  return false;
}

// A 0.1.0 installation with player data and a staged 0.1.1 that renames a runtime DLL and replaces the helper.
struct TransactionScenario {
  TempDir temp;
  UpdateJob job;
  FileList old_files = {{"catherine_full_body.exe", "old launcher"}, {"trg-updater.exe", "old helper"},
                        {"SDL3.dll", "old sdl"}, {"avcodec-62.dll", "old codec"}, {"README.txt", "old readme"}};
  FileList new_files = {{"catherine_full_body.exe", "new launcher"}, {"trg-updater.exe", "new helper"},
                        {"SDL3.dll", "new sdl"}, {"avcodec-63.dll", "new codec"}, {"README.txt", "new readme"},
                        {"assets/launcher/new.png", "new art"}};
  Hashes player;

  TransactionScenario() {
    std::string manifest;
    for (const auto& [name, content] : new_files) {
      manifest += name + "\n";
    }
    MakeJob(job, temp.path, manifest);
    WriteFiles(job.install_dir, old_files);
    WritePlayerData(job.install_dir);
    WriteFiles(job.staging_dir, new_files);
    player = PlayerHashes(job.install_dir);
  }
  const std::filesystem::path& install() const { return job.install_dir; }
  bool Old() const {
    return FilesIntact(install(), old_files) && !std::filesystem::exists(install() / "avcodec-63.dll") &&
           !std::filesystem::exists(install() / "assets" / "launcher" / "new.png");
  }
  bool New() const { return FilesIntact(install(), new_files); }
  bool PlayerIntact() const { return SameHashes(player, PlayerHashes(install())); }
  bool Pending() const { return HasInterruptedInstall(install()); }
};

InstallOptions StopAt(std::string stage, size_t at) {
  InstallOptions options;
  options.checkpoint = [stage, at](std::string_view now, size_t index) { return !(now == stage && index == at); };
  return options;
}

void TestInterruptedBackup() {
  std::printf("interrupted during backup\n");
  TransactionScenario s;
  CHECK(InstallFiles(s.job, StopAt("backup", 1), false).status == InstallStatus::kInterrupted);
  CHECK(s.Pending() && s.Old() && s.PlayerIntact());
  const RecoveryOutcome recovered = RecoverInterruptedInstall(s.install(), {});
  CHECK(recovered.status == RecoveryStatus::kRecovered);
  CHECK(recovered.restart_executable == s.job.restart_executable);
  CHECK(!s.Pending() && s.Old() && s.PlayerIntact());
  CHECK(!std::filesystem::exists(s.job.backup_dir) && !HasLeftovers(s.install()));
  CHECK(InstallFiles(s.job, {}, false).status == InstallStatus::kSuccess);
  CHECK(s.New() && s.PlayerIntact() && !s.Pending());
}

void TestInterruptedReplacement() {
  std::printf("interrupted during replacement, the helper included\n");
  TransactionScenario s;
  CHECK(InstallFiles(s.job, StopAt("replace", 2), false).status == InstallStatus::kInterrupted);
  CHECK(s.Pending() && ReadFile(s.install() / "catherine_full_body.exe") == "new launcher");
  CHECK(ReadFile(s.install() / "trg-updater.exe") == "new helper");
  WriteFile(s.install() / ".trg-update-999-3-0.tmp", "partial copy");
  CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kRecovered);
  CHECK(!s.Pending() && s.Old() && s.PlayerIntact());
  CHECK(!std::filesystem::exists(s.job.backup_dir) && !HasLeftovers(s.install()));
}

void TestInterruptedRollback() {
  std::printf("interrupted during rollback and during recovery\n");
  TransactionScenario s;
  int replacements = 0;
  InstallOptions options = StopAt("rollback", 1);
  options.replace = [&replacements](const std::filesystem::path& from, const std::filesystem::path& to) {
    if (++replacements == 4) {
      return false;
    }
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    return !ec;
  };
  CHECK(InstallFiles(s.job, options, false).status == InstallStatus::kInterrupted);
  CHECK(s.Pending() && s.PlayerIntact());
  CHECK(RecoverInterruptedInstall(s.install(), StopAt("rollback", 0)).status == RecoveryStatus::kInterrupted);
  CHECK(s.Pending());
  CHECK(ReadFile(s.job.backup_dir / "catherine_full_body.exe") == "old launcher");
  CHECK(ReadFile(s.job.backup_dir / "trg-updater.exe") == "old helper");
  CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kRecovered);
  CHECK(!s.Pending() && s.Old() && s.PlayerIntact() && !HasLeftovers(s.install()));
}

void TestInterruptedAfterCommit() {
  std::printf("interrupted after the commit\n");
  TransactionScenario s;
  CHECK(InstallFiles(s.job, StopAt("commit", 0), false).status == InstallStatus::kInterrupted);
  CHECK(!s.Pending() && s.New() && s.PlayerIntact());
  CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kNothingPending);
  CHECK(s.New());
}

void TestPendingRecoveredBeforeInstall() {
  std::printf("an interrupted update undone before the next install\n");
  TransactionScenario s;
  CHECK(InstallFiles(s.job, StopAt("replace", 1), false).status == InstallStatus::kInterrupted);
  CHECK(InstallFiles(s.job, {}, false).status == InstallStatus::kSuccess);
  CHECK(!s.Pending() && s.New() && s.PlayerIntact() && !HasLeftovers(s.install()));
}

void TestUnsafeJournals() {
  std::printf("unsafe interrupted-update records\n");
  TransactionScenario s;
  const std::filesystem::path journal = s.install() / "trg-updater.pending";
  const std::filesystem::path sentinel = s.temp.path / "keep.txt";
  WriteFile(sentinel, "outside");
  const std::string restart = "restart=" + Utf8Path(s.job.restart_executable) + "\n";
  const std::vector<std::string> bodies = {
      "backup_dir=" + Utf8Path(s.temp.path) + "\n" + restart + "old=catherine_full_body.exe\n",
      "backup_dir=" + Utf8Path(s.temp.path.root_path()) + "\n" + restart + "old=catherine_full_body.exe\n",
      "backup_dir=" + Utf8Path(s.job.backup_dir) + "\n" + restart + "old=user/cfb.ini\n",
      "backup_dir=" + Utf8Path(s.job.backup_dir) + "\nrestart=" + Utf8Path(s.temp.path / "x.exe") +
          "\nold=catherine_full_body.exe\n",
      "backup_dir=" + Utf8Path(s.job.backup_dir) + "\n" + restart + "old=catherine_full_body.exe\n",
      "damaged",
  };
  for (const std::string& body : bodies) {
    WriteFile(journal, "format=1\nstate=replace\n" + body);
    CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kFailed);
    CHECK(ReadFile(journal).find("recovery_failed=1") != std::string::npos);
    CHECK(ReadFile(sentinel) == "outside" && s.Old() && s.PlayerIntact());
  }
  CHECK(InstallFiles(s.job, {}, false).status == InstallStatus::kRecoveryFailed);
  CHECK(s.Old() && s.PlayerIntact());
}

void TestInsufficientSpace() {
  std::printf("insufficient disk space\n");
  TransactionScenario s;
  InstallOptions full;
  full.free_space = [](const std::filesystem::path&) { return std::optional<std::uintmax_t>(1u << 20); };
  CHECK(InstallFiles(s.job, full, false).status == InstallStatus::kInsufficientSpace);
  CHECK(!s.Pending() && s.Old() && s.PlayerIntact() && !HasLeftovers(s.install()));
  CHECK(!std::filesystem::exists(s.job.backup_dir));

  TransactionScenario unknown;
  InstallOptions unmeasured;
  unmeasured.free_space = [](const std::filesystem::path&) { return std::optional<std::uintmax_t>(); };
  CHECK(InstallFiles(unknown.job, unmeasured, false).status == InstallStatus::kSuccess);
  CHECK(unknown.New() && unknown.PlayerIntact());
}

// Files the interrupted update had not reached yet already hold their old content; one held open stays as it is.
void TestRecoveryKeepsMatchingFiles() {
  std::printf("recovery leaves files that already match the backup\n");
  TransactionScenario s;
  CHECK(InstallFiles(s.job, StopAt("replace", 2), false).status == InstallStatus::kInterrupted);
  CHECK(ReadFile(s.install() / "README.txt") == "old readme");
#if defined(_WIN32)
  const HANDLE held = CreateFileW((s.install() / "README.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  CHECK(held != INVALID_HANDLE_VALUE);
#endif
  CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kRecovered);
#if defined(_WIN32)
  if (held != INVALID_HANDLE_VALUE) {
    CloseHandle(held);
  }
#endif
  CHECK(!s.Pending() && s.Old() && s.PlayerIntact() && !HasLeftovers(s.install()));
  CHECK(!std::filesystem::exists(s.job.backup_dir));
}

// Cloud folders put reparse points on ordinary folders; only a link can lead a write elsewhere.
void TestCloudReparsePoints() {
#if defined(_WIN32)
  std::printf("reparse points that are not links\n");
  TempDir temp;
  const std::filesystem::path cloud = temp.path / "cloud";
  CHECK(MakeOpaqueReparsePoint(cloud));
  CHECK((GetFileAttributesW(cloud.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
  CHECK(!HasReparseAncestor(cloud / "file.bin", temp.path));
  CHECK(RemoveDirectoryW(cloud.c_str()));
#endif
}

void TestReparsePoints() {
  std::printf("installation folders with reparse points\n");
#if defined(_WIN32)
  TransactionScenario s;
  const std::filesystem::path outside = s.temp.path / "outside";
  WriteFile(outside / "launcher" / "keep.png", "outside");
  CHECK(MakeJunction(s.install() / "assets", outside));
  CHECK(InstallFiles(s.job, {}, false).status == InstallStatus::kInvalidJob);
  CHECK(!std::filesystem::exists(outside / "launcher" / "new.png"));
  CHECK(ReadFile(outside / "launcher" / "keep.png") == "outside");
  CHECK(!s.Pending() && FilesIntact(s.install(), s.old_files) && s.PlayerIntact());

  TransactionScenario linked;
  const std::filesystem::path link = linked.temp.path / "linked install";
  CHECK(MakeJunction(link, linked.install()));
  UpdateJob job = linked.job;
  job.install_dir = link;
  job.restart_executable = link / "catherine_full_body.exe";
  CHECK(InstallFiles(job, {}, false).status == InstallStatus::kInvalidJob);
  CHECK(linked.Old() && linked.PlayerIntact() && !linked.Pending());
  std::error_code ec;
  std::filesystem::remove(link, ec);
#endif
}

void Age(const std::filesystem::path& folder, int days) {
  std::error_code ec;
  std::filesystem::last_write_time(
      folder, std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * days), ec);
  CHECK(!ec);
}

void CleanStaleNow() {
  RemoveStaleUpdateWorkspaces(std::filesystem::file_time_type::clock::now() - std::chrono::hours(24));
}

void CleanEveryAge() { RemoveStaleUpdateWorkspaces(std::filesystem::file_time_type::max()); }

void TestWorkspaceNamespace() {
  std::printf("a workspace name of this program's own\n");
  const std::filesystem::path workspace = MakeWorkspace();
  const std::string name = Utf8Path(workspace.filename());
  CHECK(IsUpdateWorkspace(workspace));
  // The prefixes other updaters sweep after a day.
  for (const std::string_view foreign : {"trg-update-", "iron-man-2-update-"}) {
    CHECK(!name.starts_with(foreign));
    CHECK(!kWorkspacePrefix.starts_with(foreign) && !foreign.starts_with(kWorkspacePrefix));
  }
}

void TestStaleWorkspaces() {
  std::printf("stale workspace cleanup\n");
  TempDir temp;
  const isolation::ScopedTemporaryFolder scope(temp.path);
  const std::filesystem::path expired = MakeWorkspace();
  WriteFile(expired / "staging" / "file.bin", "staged");
  std::filesystem::create_directory(expired / "backup");
  const std::filesystem::path fresh = MakeWorkspace();
  const std::filesystem::path pending = MakeWorkspace();
  WriteFile(pending / "backup" / "catherine_full_body.exe", "old launcher");
  const std::filesystem::path unmarked = temp.path / (std::string(kWorkspacePrefix) + "unmarked");
  WriteFile(unmarked / "keep.txt", "keep");
  const std::filesystem::path other_owner = temp.path / (std::string(kWorkspacePrefix) + "other-owner");
  WriteFile(other_owner / "owner.txt", "another-program");
  WriteFile(other_owner / "keep.txt", "keep");
  const std::filesystem::path generic = temp.path / "trg-update-4242-1700000000000";
  WriteFile(generic / "backup" / "game.exe", "their backup");
  const std::filesystem::path generic_marked = temp.path / "trg-update-4243-1700000000000";
  WriteFile(generic_marked / "owner.txt", std::string(kWorkspaceOwner));
  const std::filesystem::path other_program = temp.path / "iron-man-2-update-1-1";
  WriteFile(other_program / "keep.txt", "keep");
  for (const std::filesystem::path& folder :
       {expired, pending, unmarked, other_owner, generic, generic_marked, other_program}) {
    Age(folder, 400);
  }

  const std::atomic<bool> stopped{true};
  RemoveStaleUpdateWorkspaces(std::filesystem::file_time_type::max(), &stopped);
  CHECK(std::filesystem::exists(expired) && std::filesystem::exists(fresh));

  CleanStaleNow();
  CHECK(!std::filesystem::exists(expired));
  CHECK(std::filesystem::exists(fresh));
  CHECK(ReadFile(pending / "backup" / "catherine_full_body.exe") == "old launcher");
  CHECK(ReadFile(unmarked / "keep.txt") == "keep");
  CHECK(ReadFile(other_owner / "keep.txt") == "keep");
  CHECK(ReadFile(generic / "backup" / "game.exe") == "their backup");
  CHECK(std::filesystem::exists(generic_marked));
  CHECK(ReadFile(other_program / "keep.txt") == "keep");

  CleanEveryAge();
  CHECK(!std::filesystem::exists(fresh));
  CHECK(ReadFile(pending / "backup" / "catherine_full_body.exe") == "old launcher");
  CHECK(ReadFile(generic / "backup" / "game.exe") == "their backup");
}

void TestRefusedRemovals() {
  std::printf("refused workspace removals\n");
  TempDir temp;
  const isolation::ScopedTemporaryFolder scope(temp.path);
  const std::filesystem::path owned = MakeWorkspace();
  const std::filesystem::path foreign = temp.path / "trg-update-1-1";
  WriteFile(foreign / "sub" / "keep.txt", "keep");
  const std::filesystem::path unmarked = temp.path / (std::string(kWorkspacePrefix) + "unmarked");
  WriteFile(unmarked / "keep.txt", "keep");
  const std::filesystem::path nested = temp.path / "nested" / (std::string(kWorkspacePrefix) + "deeper");
  WriteFile(nested / "owner.txt", std::string(kWorkspaceOwner));

  CHECK(!RemoveUpdateFolder({}));
  CHECK(!RemoveUpdateFolder(owned.filename()));
  CHECK(!RemoveUpdateFolder(temp.path));
  CHECK(!RemoveUpdateFolder(temp.path.parent_path()));
  CHECK(!RemoveUpdateFolder(foreign));
  CHECK(!RemoveUpdateFolder(foreign / "sub"));
  CHECK(!RemoveUpdateFolder(owned / ".." / foreign.filename()));
  CHECK(!RemoveUpdateFolder(unmarked));
  CHECK(!RemoveUpdateFolder(nested));
  CHECK(std::filesystem::exists(owned) && std::filesystem::exists(nested));
  CHECK(ReadFile(foreign / "sub" / "keep.txt") == "keep");
  CHECK(ReadFile(unmarked / "keep.txt") == "keep");

#if defined(_WIN32)
  const std::filesystem::path outside = temp.path / "outside";
  WriteFile(outside / "sub" / "keep.txt", "outside");
  WriteFile(outside / "owner.txt", std::string(kWorkspaceOwner));
  const std::filesystem::path link = owned / "staging" / "link";
  std::filesystem::create_directory(owned / "staging");
  CHECK(MakeJunction(link, outside));
  CHECK(!RemoveUpdateFolder(owned));
  CHECK(!RemoveUpdateFolder(link));
  CHECK(!RemoveUpdateFolder(link / "sub"));
  CleanEveryAge();
  CHECK(IsUpdateWorkspace(owned));
  CHECK(ReadFile(outside / "sub" / "keep.txt") == "outside");

  const std::filesystem::path posing = temp.path / (std::string(kWorkspacePrefix) + "posing");
  CHECK(MakeJunction(posing, outside));
  CHECK(!IsUpdateWorkspace(posing));
  CHECK(!RemoveUpdateFolder(posing));
  CleanEveryAge();
  CHECK(ReadFile(outside / "sub" / "keep.txt") == "outside");
  std::error_code ec;
  std::filesystem::remove(posing, ec);
  std::filesystem::remove(link, ec);
#endif

  CHECK(RemoveUpdateFolder(owned));
  CHECK(!std::filesystem::exists(owned));
}

void TestAgedPendingBackup() {
  std::printf("a pending backup kept whatever its age\n");
  TransactionScenario s;
  CHECK(InstallFiles(s.job, StopAt("replace", 2), false).status == InstallStatus::kInterrupted);
  Age(s.job.backup_dir.parent_path(), 400);
  CleanStaleNow();
  CleanEveryAge();
  CHECK(ReadFile(s.job.backup_dir / "catherine_full_body.exe") == "old launcher");
  CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kRecovered);
  CHECK(!s.Pending() && s.Old() && s.PlayerIntact());
  CHECK(!std::filesystem::exists(s.job.backup_dir));
}

void TestLegacyWorkspaceRecovery() {
  std::printf("recovery from a folder named the earlier way\n");
  TransactionScenario s;
  const std::filesystem::path legacy = std::filesystem::temp_directory_path() / "trg-update-4242-1700000000000";
  UpdateJob job = s.job;
  job.staging_dir = legacy / "staging";
  job.backup_dir = legacy / "backup";
  WriteFiles(job.staging_dir, s.new_files);
  CHECK(InstallFiles(job, StopAt("replace", 2), false).status == InstallStatus::kInterrupted);
  CleanEveryAge();
  CHECK(ReadFile(job.backup_dir / "catherine_full_body.exe") == "old launcher");
  CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kRecovered);
  CHECK(!s.Pending() && s.Old() && s.PlayerIntact() && !HasLeftovers(s.install()));
  // The name cannot say whose folder it is, so it stays.
  CHECK(ReadFile(job.backup_dir / "catherine_full_body.exe") == "old launcher");
}

void TestIsolation() {
  std::printf("tests stay inside their own temporary folder\n");
  const std::filesystem::path repo = PathFromUtf8(CFB_SOURCE_DIR);
  TempDir temp;
  for (const std::filesystem::path& refused :
       {std::filesystem::path(), std::filesystem::path("."), std::filesystem::path(".."), repo, repo / ".git",
        repo / ".claude", repo / "tests", repo.parent_path(), temp.path.root_path()}) {
    CHECK(!isolation::ValidateIsolatedTestRoot(refused, repo));
  }
  CHECK(isolation::ValidateIsolatedTestRoot(temp.path, repo));
  CHECK(!isolation::IsolatedTempDir("cfb-missing", repo, temp.path / "missing").ok());
  CHECK(!isolation::IsolatedTempDir("..", repo, temp.path).ok());

  const std::filesystem::path outer = MakeWorkspace();
  {
    const isolation::ScopedTemporaryFolder missing(temp.path / "missing");
    std::error_code ec;
    CHECK(std::filesystem::temp_directory_path(ec).empty() && ec);
    CHECK(!isolation::IsolatedTempDir("cfb-fallback", repo).ok());
    CleanEveryAge();
    CHECK(!RemoveUpdateFolder(outer));
  }
  {
    std::filesystem::create_directory(temp.path / "inner");
    const isolation::ScopedTemporaryFolder inner(temp.path / "inner");
    CleanEveryAge();
    CHECK(!RemoveUpdateFolder(outer));
  }
  CHECK(std::filesystem::exists(outer));

#if defined(_WIN32)
  const std::filesystem::path outside = temp.path / "outside";
  WriteFile(outside / "keep.txt", "outside");
  isolation::IsolatedTempDir linked("cfb-linked", repo, temp.path);
  CHECK(linked.ok());
  CHECK(MakeJunction(linked.path() / "link", outside));
  CHECK(!linked.Cleanup());
  CHECK(ReadFile(outside / "keep.txt") == "outside");
  std::error_code ec;
  std::filesystem::remove(linked.path() / "link", ec);
  CHECK(linked.Cleanup());
#endif
}

void TestUrlPolicy() {
  std::printf("Update address policy\n");
  const std::vector<std::string> hosts = GitHubReleaseHosts();
  CHECK(UrlHostAllowed("https://api.github.com/repos/saulob/catherine-full-body-pc/releases/latest", hosts));
  CHECK(UrlHostAllowed("https://release-assets.githubusercontent.com/github-production-release-asset/1?sig=a", hosts));
  CHECK(UrlHostAllowed("https://objects.githubusercontent.com/x", hosts));
  CHECK(UrlHostAllowed("HTTPS://GitHub.com:443/saulob", hosts));
  CHECK(!UrlHostAllowed("http://github.com/saulob", hosts));
  CHECK(!UrlHostAllowed("https://example.com/github.com", hosts));
  CHECK(!UrlHostAllowed("https://github.com.example.com/x", hosts));
  CHECK(!UrlHostAllowed("https://github.com@example.com/x", hosts));
  CHECK(!UrlHostAllowed("https://github.com:8443/x", hosts));
  CHECK(!UrlHostAllowed("https://github.com\\@example.com/x", hosts));
  CHECK(!UrlHostAllowed("https://", hosts));
  CHECK(!UrlHostAllowed("https://github.com/x", {}));

  const std::string prefix = "https://github.com/saulob/catherine-full-body-pc/releases/download/";
  CHECK(UrlAllowed(prefix + "v1.1.0/CatherineFullBodyPC-v1.1.0-windows-x64.zip", hosts, prefix));
  CHECK(UrlAllowed(prefix + "v1.1.0/CatherineFullBodyPC-v1.1.0-windows-x64.zip.sha256", hosts, prefix));
  CHECK(UrlAllowed(prefix + "v1.1.0/..CatherineFullBodyPC", hosts, prefix));
  CHECK(UrlAllowed(prefix + "v1/x?a=../../b", hosts, prefix));
  for (const char* escape : {"../../../evil/repo/releases/download/v1/x", "v1/../../../../evil/x", "v1/./x", "v1/..",
                             "%2e%2e/%2E%2e/x", "v1/.%2E/x", "v1/%2e/x"}) {
    CHECK(!UrlAllowed(prefix + escape, hosts, prefix));
  }
  CHECK(!UrlAllowed("https://github.com/someone/else/releases/download/v1/CatherineFullBodyPC-v1-windows-x64.zip", hosts,
                    prefix));
  CHECK(!UrlAllowed("https://objects.githubusercontent.com/CatherineFullBodyPC-v1.1.0-windows-x64.zip", hosts, prefix));
  CHECK(!UrlAllowed("http://github.com/saulob/catherine-full-body-pc/releases/download/v1.1.0/a.zip", hosts, prefix));
  CHECK(UrlAllowed("https://github.com/anything", hosts, ""));
}

void TestLoopbackAddresses() {
  std::printf("addresses of the manual UI test launcher\n");
  CHECK(IsLoopbackUrl("http://127.0.0.1:50000/notes"));
  CHECK(!IsLoopbackUrl("https://127.0.0.1:50000/notes"));
  CHECK(!IsLoopbackUrl("http://127.0.0.1/notes"));
  CHECK(!IsLoopbackUrl("http://127.0.0.1:50000"));
  CHECK(!IsLoopbackUrl("http://127.0.0.1:80@example.com/x"));
  CHECK(!IsLoopbackUrl("http://127.0.0.1.example.com:80/x"));
  CHECK(!IsLoopbackUrl("http://localhost:50000/x"));
  CHECK(!IsLoopbackUrl("https://github.com/saulob/catherine-full-body-pc/releases/latest"));
}

void TestPaths() {
  std::printf("path safety\n");
  CHECK(IsSafeRelativePath("catherine_full_body.exe"));
  CHECK(IsSafeRelativePath("trg-updater.exe"));
  CHECK(IsSafeRelativePath("assets/launcher/header-art.png"));
  CHECK(IsSafeRelativePath("./catherine_full_body.exe"));
  CHECK(IsSafeRelativePath("CatherineFullBodyPC-v0.7.0-windows-x64/catherine_full_body.exe"));
  CHECK(!IsSafeRelativePath("../catherine_full_body.exe"));
  CHECK(!IsSafeRelativePath("/absolute"));
  CHECK(!IsSafeRelativePath("C:/catherine_full_body.exe"));
  CHECK(!IsSafeRelativePath("\\\\server\\share"));
  CHECK(!IsSafeRelativePath("a//b"));
  CHECK(!IsSafeRelativePath("a/./../b"));
  for (const auto& [name, content] : PlayerData()) {
    CHECK(IsProtectedRelativePath(name));
  }
  CHECK(IsProtectedRelativePath("game/eboot.bin"));
  CHECK(IsProtectedRelativePath("user/savedata/1/CUSA14836/SAVE0.DAT"));
  CHECK(IsProtectedRelativePath("user/trophy/NPWR12345_00/trophy.trp"));
  CHECK(IsProtectedRelativePath("logs/catherine_full_body_433_2.dmp"));
  CHECK(IsProtectedRelativePath("catherine_full_body_433.dmp"));
  CHECK(IsProtectedRelativePath("Crash.DMP"));
  CHECK(IsProtectedRelativePath("cache/CUSA14836/a.spv"));
  CHECK(IsProtectedRelativePath("cfb.ini"));
  CHECK(IsProtectedRelativePath("online_identity.ini"));
  CHECK(IsProtectedRelativePath("bug_reports.json"));
  CHECK(IsProtectedRelativePath("bug_report_pending.json"));
  CHECK(IsProtectedRelativePath("CUSA14836.sav"));
  CHECK(IsProtectedRelativePath("a.cfb-work"));
  CHECK(IsProtectedRelativePath("sce_sys/param.sfo"));
  CHECK(IsProtectedRelativePath("game.pkg"));
  CHECK(!IsProtectedRelativePath("catherine_full_body.exe"));
  CHECK(!IsProtectedRelativePath("recomplauncher.json"));
  CHECK(IsProtectedRelativePath("assets/recomplauncher.json"));
  CHECK(!IsProtectedRelativePath("trg-updater.exe"));
  CHECK(!IsProtectedRelativePath("SDL3.dll"));
  CHECK(!IsProtectedRelativePath("avcodec-63.dll"));
  CHECK(!IsProtectedRelativePath("README.txt"));
  CHECK(!IsProtectedRelativePath("assets/launcher/header-art.png"));
  // A release never ships data formats (tools\check-release-folder.ps1), so none may replace one.
  CHECK(IsProtectedRelativePath("assets/launcher/new-art.json"));
  CHECK(IsProtectedRelativePath("settings.ini"));
  CHECK(IsProtectedRelativePath("profile.dat"));
  CHECK(IsProtectedRelativePath("online_identity.ini.new123"));
  CHECK(IsProtectedRelativePath("bug_reports.json.corrupt"));
  CHECK(IsProtectedRelativePath("user.lock"));
  CHECK(IsProtectedRelativePath("trg-updater.pending"));
  CHECK(IsProtectedRelativePath("backup.zip"));
  CHECK(!IsProtectedRelativePath("avcodec-99.dll"));
  CHECK(!IsProtectedRelativePath("licenses/THIRD-PARTY-LICENSES.txt"));
  CHECK(!IsProtectedRelativePath("licenses/ffmpeg/COPYING.LGPLv2.1"));
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  isolation::TestTemporaryRoot temporary("cfb-unit", PathFromUtf8(CFB_SOURCE_DIR));
  TestVersions();
  TestReleases();
  TestSha256();
  TestZipAndStaging();
  TestLinkedStaging();
  TestJobs();
  TestManifest();
  TestSameVersionReplacement();
  TestRollback(true);
  TestRollback(false);
  TestPackagingNames();
  TestConfig();
#if !defined(_WIN32)
  TestAppImageSwap();
  TestAppImagePermissions();
  TestAppImageRefusals();
  TestAppImageRecovery();
  TestAppImageUpdateEndToEnd();
#endif
  TestUpdateEndToEnd(false);
  TestUpdateEndToEnd(true);
  TestInterruptedBackup();
  TestInterruptedReplacement();
  TestInterruptedRollback();
  TestInterruptedAfterCommit();
  TestPendingRecoveredBeforeInstall();
  TestUnsafeJournals();
  TestInsufficientSpace();
  TestRecoveryKeepsMatchingFiles();
  TestReparsePoints();
  TestCloudReparsePoints();
  TestWorkspaceNamespace();
  TestStaleWorkspaces();
  TestRefusedRemovals();
  TestAgedPendingBackup();
  TestLegacyWorkspaceRecovery();
  TestIsolation();
  TestUrlPolicy();
  TestPaths();
  TestLoopbackAddresses();
  const std::string temporary_folder = Utf8Path(temporary.path());
  if (!temporary.Cleanup()) {
    ++g_failures;
    std::printf("  FAIL cannot clean %s\n", temporary_folder.c_str());
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
