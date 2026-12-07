#pragma once

#include <cstdint>
#include <string>
#include <vector>

// A minimal x64 PE image with one section holding an import table that names `imports`. It is read, never run.
inline std::string MakeSyntheticPe(const std::vector<std::string>& imports) {
  constexpr std::uint32_t kPeOffset = 0x80;
  constexpr std::uint32_t kOptionalSize = 240;
  constexpr std::uint32_t kSectionRva = 0x1000;
  constexpr std::uint32_t kSectionRaw = 0x200;

  std::string section((imports.size() + 1) * 20, '\0');
  std::vector<std::uint32_t> name_offsets;
  for (const std::string& name : imports) {
    name_offsets.push_back(std::uint32_t(section.size()));
    section += name;
    section += '\0';
  }
  const auto put = [](std::string& bytes, size_t at, std::uint32_t value, int size) {
    for (int i = 0; i < size; ++i) {
      bytes[at + size_t(i)] = char((value >> (8 * i)) & 0xff);
    }
  };
  for (size_t i = 0; i < imports.size(); ++i) {
    put(section, i * 20 + 12, kSectionRva + name_offsets[i], 4);
  }
  const std::uint32_t section_size = std::uint32_t(section.size());
  section.resize((section.size() + 0x1ff) & ~size_t(0x1ff), '\0');

  std::string image(kSectionRaw, '\0');
  image[0] = 'M';
  image[1] = 'Z';
  put(image, 0x3c, kPeOffset, 4);
  image.replace(kPeOffset, 4, std::string("PE\0\0", 4));
  put(image, kPeOffset + 4, 0x8664, 2);
  put(image, kPeOffset + 6, 1, 2);
  put(image, kPeOffset + 20, kOptionalSize, 2);
  const std::uint32_t optional = kPeOffset + 24;
  put(image, optional, 0x20b, 2);
  put(image, optional + 108, 16, 4);
  put(image, optional + 120, kSectionRva, 4);
  put(image, optional + 124, std::uint32_t((imports.size() + 1) * 20), 4);
  const std::uint32_t header = optional + kOptionalSize;
  image.replace(header, 6, ".idata");
  put(image, header + 8, section_size, 4);
  put(image, header + 12, kSectionRva, 4);
  put(image, header + 16, std::uint32_t(section.size()), 4);
  put(image, header + 20, kSectionRaw, 4);
  return image + section;
}
