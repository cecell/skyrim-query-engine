#include "settings.h"

#include <windows.h>
#include <shlobj.h>

#include <cstdio>
#include <mutex>

#include "pattern_value.h"

namespace skqe {
namespace {

std::mutex g_lock;

std::string Utf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring FilePath() { return SettingsDir() + L"\\settings.json"; }

Value Load() {
    Value v = Value::Map();
    FILE* f = nullptr;
    if (_wfopen_s(&f, FilePath().c_str(), L"rb") != 0 || !f) return v;
    std::string text;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) text.append(buf, n);
    fclose(f);
    Value parsed;
    std::string err;
    if (ParseJson(text, &parsed, &err) && parsed.kind() == Value::Kind::Map) v = parsed;
    return v;
}

}  // namespace

std::wstring SettingsDir() {
    wchar_t env[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"SKQE_SETTINGS_DIR", env, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        CreateDirectoryW(env, nullptr);
        return env;
    }
    wchar_t* p = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) dir = p;
    CoTaskMemFree(p);
    dir += L"\\skqe";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::string GetSetting(const std::string& key) {
    std::lock_guard<std::mutex> g(g_lock);
    Value v = Load();
    const Value* x = v.Find(key);
    return x && x->kind() == Value::Kind::String ? x->AsString() : std::string();
}

bool SetSetting(const std::string& key, const std::string& value, std::string* error) {
    std::lock_guard<std::mutex> g(g_lock);
    Value v = Load();
    Value out = Value::Map();  // rewritten without the key when the value is empty
    for (const auto& kv : v.Members())
        if (kv.first != key) out.Set(kv.first, kv.second);
    if (!value.empty()) out.Set(key, Value::Str(value));
    std::string text;
    WriteJson(out, &text);
    text += "\n";
    // Written beside, then moved over: a crash never leaves half a file.
    const std::wstring path = FilePath(), tmp = path + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) {
        *error = "cannot write " + Utf8(tmp);
        return false;
    }
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        *error = "cannot write " + Utf8(path);
        return false;
    }
    return true;
}

}  // namespace skqe
