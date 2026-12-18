#include "settings.h"
#include "side_files.h"

#include "platform/platform.h"
#include "platform/fs.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>

#include "pattern_value.h"

namespace skqe {
namespace {

std::mutex g_lock;
std::wstring g_override;  // --settings <file>

std::string Utf8(const std::wstring& w) {
    return platform::ToUtf8(w);
}

// The folder of the default settings file (SKQE_SETTINGS_DIR, else %LOCALAPPDATA%\skqe; on Linux
// $XDG_CONFIG_HOME/skqe, normally ~/.config/skqe; on macOS ~/Library/Application Support/skqe), created when missing.
std::wstring DefaultDir() {
    std::wstring env;
    if (platform::GetEnv("SKQE_SETTINGS_DIR", &env) && !env.empty()) {
        platform::MakeDir(env);
        return env;
    }
    std::wstring dir = platform::ConfigDir() + platform::kSep + L"skqe";
#ifndef _WIN32
    std::error_code ec;
    skqe::pfs::create_directories(platform::ResolveCase(dir), ec);  // ~/.config may not exist yet
#endif
    platform::MakeDir(dir);
    return dir;
}

// A value's text for the readers: a string as is; a number as its decimal text; a boolean as on / off (what the
// diagnostic key reads). False for null, lists and maps (ignored).
bool ScalarText(const Value& v, std::string* out) {
    char b[64];
    switch (v.kind()) {
        case Value::Kind::String: *out = v.AsString(); return true;
        case Value::Kind::Int: snprintf(b, sizeof(b), "%lld", static_cast<long long>(v.AsInt())); *out = b; return true;
        case Value::Kind::Float: snprintf(b, sizeof(b), "%.15g", v.AsFloat()); *out = b; return true;
        case Value::Kind::Bool: *out = v.AsBool() ? "on" : "off"; return true;
        default: return false;
    }
}

// The settings file; the caller holds g_lock.
std::wstring FilePath() { return g_override.empty() ? DefaultDir() + platform::kSep + L"settings.json" : g_override; }

Value Load(const std::wstring& path) {
    Value v = Value::Map();
    FILE* f = platform::OpenFile(path, "rb");
    if (!f) return v;
    std::string text;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) text.append(buf, n);
    fclose(f);
    Value parsed;
    std::string err;
    if (ParseJson(text, &parsed, &err) && parsed.kind() == Value::Kind::Map) v = parsed;
    return v;
}

Value Load() { return Load(FilePath()); }

// Sets (empty value: removes) each key in `path`, keeping every other key; the caller holds g_lock.
bool Update(const std::wstring& path, const std::vector<std::pair<std::string, std::string>>& changes, std::string* error) {
    // --settings can name any file: one that is not a settings file is never rewritten.
    std::string why;
    const auto isSettings = [](const std::string& head) {
        const size_t at = head.find_first_not_of(" \t\r\n\xEF\xBB\xBF");
        return at == std::string::npos || head[at] == '{';
    };
    if (IsLoadOrderFileName(path)) {
        *error = Utf8(path) + " is a load order file, not a settings file: it is left as it is; give another --settings file";
        return false;
    }
    if (!MayWriteSideFile(path, {}, isSettings, &why, "give another --settings file, or move it away") ||
        !MayWriteSideFile(path + L".tmp", {}, isSettings, &why, "give another --settings file, or move it away")) {
        *error = why;
        return false;
    }
    Value v = Load(path);
    Value out = Value::Map();  // the other keys as they were, in file order
    for (const auto& kv : v.Members()) {
        bool changed = false;
        for (const auto& c : changes) changed = changed || c.first == kv.first;
        if (!changed) out.Set(kv.first, kv.second);
    }
    for (const auto& c : changes)
        if (!c.second.empty()) out.Set(c.first, Value::Str(c.second));
    std::string text;
    WriteJson(out, &text);
    text += "\n";
    // Written beside, then moved over: a crash never leaves half a file.
    const std::wstring tmp = path + L".tmp";
    std::error_code ec;
    skqe::pfs::create_directories(platform::ResolveCase(path).parent_path(), ec);
    FILE* f = platform::OpenFile(tmp, "wb");
    if (!f) {
        *error = "cannot write " + Utf8(tmp);
        return false;
    }
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    if (!ok || !platform::MoveReplacing(tmp, path)) {
        *error = "cannot write " + Utf8(path);
        return false;
    }
    return true;
}

}  // namespace

std::wstring SettingsDir() {
    std::lock_guard<std::mutex> g(g_lock);
    return g_override.empty() ? DefaultDir() : platform::ResolveCase(g_override).parent_path().wstring();
}

std::wstring SettingsFile() {
    std::lock_guard<std::mutex> g(g_lock);
    return FilePath();
}

bool SettingsFileOverridden() {
    std::lock_guard<std::mutex> g(g_lock);
    return !g_override.empty();
}

void SetSettingsFileOverride(const std::wstring& path) {
    std::lock_guard<std::mutex> g(g_lock);
    if (path.empty()) {
        g_override.clear();
        return;
    }
    g_override = platform::FullPath(path);
}

std::string GetSetting(const std::string& key) {
    std::lock_guard<std::mutex> g(g_lock);
    Value v = Load();
    const Value* x = v.Find(key);
    std::string text;
    return x && ScalarText(*x, &text) ? text : std::string();
}

bool SetSetting(const std::string& key, const std::string& value, std::string* error) {
    std::lock_guard<std::mutex> g(g_lock);
    return Update(FilePath(), {{key, value}}, error);
}

bool SetSettings(const std::vector<std::pair<std::string, std::string>>& changes, std::string* error, const std::wstring& file) {
    std::lock_guard<std::mutex> g(g_lock);
    return Update(file.empty() ? FilePath() : file, changes, error);
}

std::vector<std::pair<std::string, std::string>> AllSettings() {
    std::lock_guard<std::mutex> g(g_lock);
    std::vector<std::pair<std::string, std::string>> out;
    Value v = Load();
    for (const auto& kv : v.Members()) {
        std::string text;
        if (ScalarText(kv.second, &text)) out.emplace_back(kv.first, text);
    }
    return out;
}

const std::vector<SettingInfo>& KnownSettings() {
    static const std::vector<SettingInfo> k = {
        {"data", "the Data folder skqe staging --set-data saved (beats the registry's game folder)"},
        {"staging", "the staging folder skqe staging --set-staging saved (beats detection)"},
        {"watch.mode", "db watch: auto (sync a change at once) or ask (confirm first)"},
        {"output.dir", "folder builds go to when --out is not given (or names a folder): <stamp>_plugin|assets[_desc].db"},
        {"output.max_gb", "size limit of that folder in GB (fractions ok; 0 or unset = none); after a build the oldest snapshot sets go to the Recycle Bin"},
        {"diagnostic", "on | off (default off): write a stats .txt next to each built database"},
        {"build.data", "default --data of build-db and build-assets (the Data folder)"},
        {"build.load_order", "default --load-order of build-db and build-assets (a plugins.txt)"},
        {"build.threads", "default --threads of build-db and build-assets (a number)"},
        {"build.staging", "default --staging of build-assets (a staging root, or auto)"},
        {"build.mo2", "default --mo2 of build-db and build-assets (an MO2 instance folder)"},
        {"build.profile", "default --profile of build-db and build-assets (an MO2 profile name)"},
        {"build.manager", "default --manager of build-assets (vortex or mo2)"},
    };
    return k;
}

std::string ValidateSetting(const std::string& key, const std::string& value) {
    if (value.empty()) return "";
    if (key == "watch.mode") return value == "auto" || value == "ask" ? "" : "watch.mode is auto or ask";
    if (key == "diagnostic") return value == "on" || value == "off" ? "" : "diagnostic is on or off";
    if (key == "build.threads") {
        char* end = nullptr;
        long n = strtol(value.c_str(), &end, 10);
        return end && !*end && n >= 1 && n <= 4096 ? "" : "build.threads is a whole number, 1 or more";
    }
    if (key == "output.max_gb") {
        char* end = nullptr;
        double d = strtod(value.c_str(), &end);
        return end && !*end && end != value.c_str() && d >= 0 && d < 1e6 ? "" : "output.max_gb is a number of GB, 0 or more";
    }
    if (key == "build.manager") return value == "vortex" || value == "mo2" ? "" : "build.manager is vortex or mo2";
    return "";
}

long long OutputMaxBytes() {
    const std::string v = GetSetting("output.max_gb");
    if (v.empty()) return 0;
    char* end = nullptr;
    const double d = strtod(v.c_str(), &end);
    if (end == v.c_str() || d <= 0) return 0;
    return static_cast<long long>(d * 1024.0 * 1024.0 * 1024.0);
}

bool DiagnosticSetting() {
    const std::string v = GetSetting("diagnostic");
    return v == "on" || v == "true";  // a JSON true reads as "on"; "true" typed as text is accepted too
}

}  // namespace skqe
