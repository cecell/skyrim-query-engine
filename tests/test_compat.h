// What the plugin writer's tests take from the system, in the wide-string spellings they were written with, behind the platform
// layer: environment variables and a few counters. Included by test_edit.cpp.
#pragma once

#include <filesystem>
#ifdef _WIN32
#include <windows.h>  // (the tests' Windows-only cases: files held open, batch files)
#endif

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "platform/platform.h"

// getenv for a wide name: the value (or nullptr) stays valid until the next call with the same name.
inline const wchar_t* GetEnvW(const wchar_t* name) {
    static std::mutex mu;
    static std::map<std::wstring, std::wstring> values;
    std::wstring v;
    if (!skqe::platform::GetEnv(skqe::platform::ToUtf8(name).c_str(), &v)) return nullptr;
    std::lock_guard<std::mutex> lock(mu);
    std::wstring& slot = values[name];
    slot = v;
    return slot.c_str();
}

// Sets an environment variable of this process; an empty or null value removes it.
inline void PutEnvW(const wchar_t* name, const wchar_t* value) {
    skqe::platform::SetEnv(skqe::platform::ToUtf8(name).c_str(), value ? std::wstring(value) : std::wstring());
}

inline unsigned CurrentProcessId() { return skqe::platform::ProcessId(); }
inline uint64_t TickCount() { return skqe::platform::TickMs(); }

// A tool built beside the test exe: skqe-w, skqe (the executable suffix of this system added).
inline std::filesystem::path ToolPath(const wchar_t* base) {
    return std::filesystem::path(skqe::platform::ExePath()).parent_path() / (std::wstring(base) + skqe::platform::kExeSuffix);
}

inline const std::wstring kSkqeWExe = std::wstring(L"skqe-w") + skqe::platform::kExeSuffix;
inline const std::wstring kSkqeExe = std::wstring(L"skqe") + skqe::platform::kExeSuffix;

// Runs a program (its command line as CreateProcessW or the shell reads it) with stdout captured into *out; stderr is captured into
// *err when given, else merged into stdout when mergeErr, else dropped. The exit code, or -1 when it did not start.
inline int RunCaptured(const std::wstring& commandLine, std::string* out, std::string* err = nullptr, bool mergeErr = false) {
    static std::atomic<unsigned> counter{0};
    const std::filesystem::path base = std::filesystem::path(skqe::platform::TempDir()) / (L"skrun_" + std::to_wstring(skqe::platform::ProcessId()) + L"_" + std::to_wstring(++counter));
    const std::filesystem::path o = base.wstring() + L".out", e = base.wstring() + L".err";
    const int rc = skqe::platform::RunCommandLineIO(commandLine, {}, o, mergeErr && !err ? std::filesystem::path() : e, 600000);
    auto slurp = [](const std::filesystem::path& p, std::string* dst) {
        std::vector<uint8_t> b;
        if (skqe::platform::ReadWholeFile(p, &b)) dst->assign(b.begin(), b.end());
        else dst->clear();
    };
    if (out) slurp(o, out);
    if (GetEnvW(L"SKQE_TEST_DEBUG")) fprintf(stderr, "RunCaptured rc=%d out=%zu cmd=%ls\n%s\n", rc, out ? out->size() : (size_t)0, commandLine.c_str(), out ? out->substr(0, 700).c_str() : "");
    if (out && skqe::platform::kSep == L'/')
        for (char& c : *out)
            if (c == '/') c = (char)92;  // the tools' text names paths with backslashes, as the tests expect (Skyrim's own spelling)
    if (err) slurp(e, err);
    skqe::platform::RemoveFile(o);
    skqe::platform::RemoveFile(e);
    return rc;
}

// A folder link made without privileges: a junction on Windows, a symbolic link elsewhere. True when the link exists afterwards.
inline bool MakeDirLink(const std::filesystem::path& link, const std::filesystem::path& target) {
    std::string ignored;
    if (skqe::platform::kSep == L'\\') RunCaptured(L"cmd /c \"mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\"\"", &ignored, nullptr, true);
    else RunCaptured(L"ln -s '" + target.wstring() + L"' '" + link.wstring() + L"'", &ignored, nullptr, true);
    std::error_code ec;
    return std::filesystem::exists(link, ec);
}

// A test (or part of one) that cannot run on this system: prints its reason and is counted in the final line.
inline int g_skipped = 0;
#define SKIP_TEST(reason)                                \
    do {                                                 \
        ++g_skipped;                                     \
        printf("  (skipped: %s)\n", reason);             \
    } while (0)
