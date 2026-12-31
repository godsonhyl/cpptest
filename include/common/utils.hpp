#pragma once

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

namespace cpptest {

// Non-owning view over a C string field. A fixed-size char array inside a
// POD quote struct (e.g. `char instrumentId[20]`) can be read without copying.
inline std::string_view toView(const char* s) noexcept {
    return s ? std::string_view(s) : std::string_view();
}

inline std::string_view toView(const std::string& s) noexcept {
    return std::string_view(s);
}

inline std::string_view toView(std::string_view s) noexcept {
    return s;
}

template <std::size_t N>
std::string_view toView(const char (&s)[N]) noexcept {
    // The array is not necessarily NUL-terminated; bound the view by N.
    const void* nul = std::memchr(s, '\0', N);
    return nul ? std::string_view(s, static_cast<const char*>(nul) - s)
               : std::string_view(s, N);
}

}  // namespace cpptest
