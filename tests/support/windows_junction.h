#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

// A directory junction, which unlike a symbolic link needs no privilege to create.
inline bool MakeJunction(const std::filesystem::path& link, const std::filesystem::path& target) {
  std::error_code ec;
  if (!std::filesystem::create_directory(link, ec)) {
    return false;
  }
  const std::wstring substitute = L"\\??\\" + target.wstring();
  const std::wstring print = target.wstring();
  const size_t substitute_bytes = substitute.size() * sizeof(wchar_t);
  const size_t print_bytes = print.size() * sizeof(wchar_t);
  // The mount point layout of REPARSE_DATA_BUFFER: tag, data length, reserved, two names as offset and length.
  std::vector<unsigned char> buffer(16 + substitute_bytes + 2 + print_bytes + 2, 0);
  const auto put = [&buffer](size_t at, unsigned long value, int bytes) {
    for (int i = 0; i < bytes; ++i) {
      buffer[at + size_t(i)] = static_cast<unsigned char>((value >> (8 * i)) & 0xff);
    }
  };
  put(0, IO_REPARSE_TAG_MOUNT_POINT, 4);
  put(4, static_cast<unsigned long>(buffer.size() - 8), 2);
  put(10, static_cast<unsigned long>(substitute_bytes), 2);
  put(12, static_cast<unsigned long>(substitute_bytes + 2), 2);
  put(14, static_cast<unsigned long>(print_bytes), 2);
  std::copy_n(reinterpret_cast<const unsigned char*>(substitute.data()), substitute_bytes, buffer.begin() + 16);
  std::copy_n(reinterpret_cast<const unsigned char*>(print.data()), print_bytes,
              buffer.begin() + 16 + std::ptrdiff_t(substitute_bytes) + 2);
  const HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD returned = 0;
  const bool made = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(), DWORD(buffer.size()), nullptr, 0,
                                    &returned, nullptr) != FALSE;
  CloseHandle(handle);
  return made;
}

// A reparse point that redirects nowhere, as cloud folders place them. Needs an empty folder.
inline bool MakeOpaqueReparsePoint(const std::filesystem::path& folder) {
  std::error_code ec;
  if (!std::filesystem::create_directory(folder, ec)) {
    return false;
  }
  REPARSE_GUID_DATA_BUFFER data{};
  data.ReparseTag = 0x00000CFB;
  data.ReparseGuid = {0x7c0ba11e, 0x0cfb, 0x4d2a, {0x9e, 0x31, 0x4a, 0x0d, 0x51, 0x62, 0x73, 0x84}};
  const HANDLE handle = CreateFileW(folder.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD returned = 0;
  const bool made = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, REPARSE_GUID_DATA_BUFFER_HEADER_SIZE,
                                    nullptr, 0, &returned, nullptr) != FALSE;
  CloseHandle(handle);
  return made;
}
