// Arguments for a printf-family call whose format says %ls (or %s) when the value may be a std::filesystem::path: on Linux a path's
// c_str() is a char*, which %ls cannot read. PW(x) gives the right pointer for a wide string, a path (made wide) or a narrow string.
#pragma once

#include <filesystem>
#include <string>

inline const wchar_t* PW(const std::wstring& w) { return w.c_str(); }
inline const wchar_t* PW(const wchar_t* w) { return w; }
inline const char* PW(const std::string& s) { return s.c_str(); }
inline const char* PW(const char* s) { return s; }
inline const wchar_t* PW(const std::filesystem::path& p) {
    thread_local std::wstring ring[16];  // (at most 4 paths are given to one call today)
    thread_local unsigned at = 0;
    std::wstring& slot = ring[at++ % 16];
    slot = p.wstring();
    return slot.c_str();
}
