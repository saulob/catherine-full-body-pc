#pragma once

#include <string_view>

// "http://127.0.0.1:<port>/..." only: nothing but digits may precede the path, so no other host can hide there.
inline bool IsLoopbackUrl(std::string_view url) {
  constexpr std::string_view kOrigin = "http://127.0.0.1:";
  if (!url.starts_with(kOrigin)) {
    return false;
  }
  url.remove_prefix(kOrigin.size());
  const size_t slash = url.find('/');
  return slash != std::string_view::npos && slash >= 1 && slash <= 5 &&
         url.substr(0, slash).find_first_not_of("0123456789") == std::string_view::npos;
}
