// The program's environment variables: SKQE_W_<NAME>. The names it had before it was called skqe-w, SKQEEDIT_<NAME>, still work for at
// least one release; the new name wins when both are set (a value that is empty counts as not set).
#pragma once

#include <windows.h>

#include <string>

namespace skqe::edit {

// GetEnvironmentVariableW for a SKQE_W_ name, falling back to the old SKQEEDIT_ spelling of it. Same return value and buffer rules.
inline DWORD SkqeWEnv(const wchar_t* name, wchar_t* buf, DWORD size) {
    DWORD n = GetEnvironmentVariableW(name, buf, size);
    if (n != 0) return n;
    const std::wstring w = name;
    if (w.rfind(L"SKQE_W_", 0) != 0) return n;
    const std::wstring old = L"SKQEEDIT_" + w.substr(7);
    return GetEnvironmentVariableW(old.c_str(), buf, size);
}

}  // namespace skqe::edit
