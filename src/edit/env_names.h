// The program's environment variables: SKQE_W_<NAME>. The names it had before it was called skqe-w, SKQEEDIT_<NAME>, still work for at
// least one release; the new name wins when both are set (a value that is empty counts as not set).
#pragma once

#include <string>

#include "platform/platform.h"

namespace skqe::edit {

// The variable's value (SKQE_W_<NAME>, else the old SKQEEDIT_<NAME>); false when neither holds a value.
inline bool SkqeWEnv(const char* name, std::wstring* value) {
    std::wstring v;
    if (skqe::platform::GetEnv(name, &v) && !v.empty()) {
        if (value) *value = std::move(v);
        return true;
    }
    const std::string n = name;
    if (n.rfind("SKQE_W_", 0) != 0) return false;
    const std::string old = "SKQEEDIT_" + n.substr(7);
    if (skqe::platform::GetEnv(old.c_str(), &v) && !v.empty()) {
        if (value) *value = std::move(v);
        return true;
    }
    return false;
}

}  // namespace skqe::edit
