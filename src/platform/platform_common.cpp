// The parts of the platform layer that are the same on every system.
#include "platform.h"

#include <cwctype>

namespace skqe::platform {

int64_t FileTimeFromUnix(int64_t seconds, int64_t nanoseconds) {
    return (seconds + 11644473600LL) * 10000000LL + nanoseconds / 100;
}

int64_t UnixFromFileTime(int64_t fileTime) { return fileTime / 10000000 - 11644473600LL; }

bool Exists(const std::filesystem::path& p) { return Stat(p, nullptr); }

bool IsFile(const std::filesystem::path& p) {
    FileInfo i;
    return Stat(p, &i) && !i.isDir;
}

bool IsDir(const std::filesystem::path& p) {
    FileInfo i;
    return Stat(p, &i) && i.isDir;
}

bool GetEnvUtf8(const char* name, std::string* value) {
    std::wstring w;
    if (!GetEnv(name, &w)) return false;
    if (value) *value = ToUtf8(w);
    return true;
}

#ifndef _WIN32
namespace {

// '*' and '?' against a name, ignoring case (FindFirstFileW's rules, without its 8.3 quirks).
bool WildMatch(std::wstring_view pat, std::wstring_view name) {
    size_t p = 0, n = 0, star = std::wstring_view::npos, mark = 0;
    while (n < name.size()) {
        if (p < pat.size() && (pat[p] == L'?' || std::towlower(pat[p]) == std::towlower(name[n]))) {
            ++p;
            ++n;
        } else if (p < pat.size() && pat[p] == L'*') {
            star = p++;
            mark = n;
        } else if (star != std::wstring_view::npos) {
            p = star + 1;
            n = ++mark;
        } else {
            return false;
        }
    }
    while (p < pat.size() && pat[p] == L'*') ++p;
    return p == pat.size();
}

}  // namespace

bool ListMatching(const std::filesystem::path& pattern, std::vector<DirEntry>* out) {
    out->clear();
    std::wstring s = pattern.wstring();
    for (auto& c : s)
        if (c == L'\\') c = L'/';
    const size_t slash = s.find_last_of(L'/');
    const std::wstring dir = slash == std::wstring::npos ? L"." : s.substr(0, slash + 1);
    const std::wstring pat = slash == std::wstring::npos ? s : s.substr(slash + 1);
    std::vector<DirEntry> all;
    if (!ListDir(dir, &all)) return false;
    for (auto& e : all)
        if (WildMatch(pat, e.name)) out->push_back(std::move(e));
    return !out->empty();
}
#endif

}  // namespace skqe::platform
