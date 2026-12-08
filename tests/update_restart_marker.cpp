#if !defined(_WIN32)
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

// Run in place of a restarted AppImage; the record appears whole, so a waiting test never reads half of it.
int main(int argc, char** argv) {
  if (argc < 2) {
    return 2;
  }
  const std::filesystem::path record(argv[1]);
  std::filesystem::path partial = record;
  partial += ".part";
  std::ofstream out(partial, std::ios::binary | std::ios::trunc);
  if (!out) {
    return 3;
  }
  out << "argc=" << argc << '\n';
  for (int i = 1; i < argc; ++i) {
    out << "arg" << i << '=' << argv[i] << '\n';
  }
  for (const char* name : {"CFB_UPDATE_TEST", "CFB_UPDATE_TEST_CURRENT_VERSION", "CFB_UPDATE_TEST_RELEASE_JSON",
                           "CFB_UPDATE_TEST_ASSET_SHA256", "APPIMAGE", "APPDIR", "ARGV0", "OWD"}) {
    out << "env_" << name << '=' << (std::getenv(name) ? "present" : "absent") << '\n';
  }
  std::error_code ec;
  out << "self=" << std::filesystem::read_symlink("/proc/self/exe", ec).string() << '\n';
  out << "cwd=" << std::filesystem::current_path(ec).string() << '\n';
  out << "done=1\n";
  out.close();
  std::filesystem::rename(partial, record, ec);
  return ec ? 4 : 0;
}
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace {

std::string Utf8(const wchar_t* text) {
  const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (length <= 1) {
    return {};
  }
  std::string result(size_t(length), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length, nullptr, nullptr);
  result.resize(size_t(length - 1));
  return result;
}

bool Present(const wchar_t* name) {
  return GetEnvironmentVariableW(name, nullptr, 0) > 0;
}

}  // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
  int count = 0;
  wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &count);
  if (!arguments) {
    return 2;
  }
  const bool hold = count >= 4 && std::wstring_view(arguments[1]) == L"--hold";
  const int output_index = hold ? 2 : 1;
  if (count <= output_index) {
    LocalFree(arguments);
    return 2;
  }
  std::ofstream out(std::filesystem::path(arguments[output_index]), std::ios::binary | std::ios::trunc);
  if (!out) {
    LocalFree(arguments);
    return 3;
  }
  out << "argc=" << count << '\n';
  for (int i = 1; i < count; ++i) {
    out << "arg" << i << '=' << Utf8(arguments[i]) << '\n';
  }
  out << "env_CFB_UPDATE_TEST=" << (Present(L"CFB_UPDATE_TEST") ? "present" : "absent") << '\n';
  out << "env_CFB_UPDATE_TEST_CURRENT_VERSION="
      << (Present(L"CFB_UPDATE_TEST_CURRENT_VERSION") ? "present" : "absent") << '\n';
  out << "env_CFB_UPDATE_TEST_RELEASE_JSON="
      << (Present(L"CFB_UPDATE_TEST_RELEASE_JSON") ? "present" : "absent") << '\n';
  out << "env_CFB_UPDATE_TEST_ASSET_SHA256="
      << (Present(L"CFB_UPDATE_TEST_ASSET_SHA256") ? "present" : "absent") << '\n';
  std::wstring temporary(32768, L'\0');
  temporary.resize(GetEnvironmentVariableW(L"TMP", temporary.data(), DWORD(temporary.size())));
  out << "temp=" << Utf8(temporary.c_str()) << '\n';
  out << "done=1\n";
  if (hold) {
    Sleep(static_cast<DWORD>(std::wcstoul(arguments[2], nullptr, 10)));
  }
  LocalFree(arguments);
  return 0;
}
#endif
