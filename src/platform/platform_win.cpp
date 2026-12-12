// The platform layer on Windows: the Win32 calls skqe has always made, moved here from their call sites.
#ifdef _WIN32
#include "platform.h"

#include <windows.h>
#include <bcrypt.h>
#include <fcntl.h>
#include <io.h>
#include <shellapi.h>
#include <shlobj.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>

namespace skqe::platform {

// ---------------------------------------------------------------- text

std::string ToUtf8(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring FromUtf8(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool IsUtf8(std::string_view s) {
    return s.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0) > 0;
}

std::wstring FromUtf8OrAnsi(std::string_view s) {
    if (s.empty()) return {};
    for (UINT cp : {static_cast<UINT>(CP_UTF8), static_cast<UINT>(CP_ACP)}) {
        const DWORD flags = cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0;
        const int n = MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) continue;
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }
    return {};
}

std::wstring From1252(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(1252, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(1252, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string To1252(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(1252, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(1252, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring LowerInvariant(std::wstring_view w) {
    std::wstring out(w);
    if (!out.empty())
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, out.data(), static_cast<int>(out.size()), out.data(),
                      static_cast<int>(out.size()), nullptr, nullptr, 0);
    return out;
}

bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

int CompareIgnoreCase(std::wstring_view a, std::wstring_view b) {
    return _wcsicmp(std::wstring(a).c_str(), std::wstring(b).c_str());
}

int CompareIgnoreCase(const char* a, const char* b) { return _stricmp(a, b); }

// ---------------------------------------------------------------- paths

std::filesystem::path ResolveCase(const std::filesystem::path& p) { return p; }

bool NamesIgnoreCase(const std::filesystem::path&) { return true; }

std::wstring NameOnDisk(const std::filesystem::path& p) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(p.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    FindClose(h);
    return fd.cFileName;
}

std::wstring FullPath(const std::wstring& p) {
    const DWORD n = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (n == 0) return p;
    std::wstring out(n, L'\0');
    const DWORD m = GetFullPathNameW(p.c_str(), n, out.data(), nullptr);
    if (m == 0 || m >= n) return p;
    out.resize(m);
    return out;
}

std::wstring FullDir(const std::wstring& d) {
    if (d.empty()) return {};
    std::wstring in = d;
    std::replace(in.begin(), in.end(), L'/', L'\\');
    std::wstring out = FullPath(in);
    if (out.empty() || out.back() != L'\\') out.push_back(L'\\');
    return out;
}

std::wstring LongPath(const std::wstring& path, size_t limit) {
    if (path.size() >= limit && path.size() > 2 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/') &&
        path.compare(0, 4, L"\\\\?\\") != 0) {
        std::wstring p = path;
        for (auto& c : p)
            if (c == L'/') c = L'\\';
        return L"\\\\?\\" + p;
    }
    return path;
}

std::wstring ExtendedPath(const std::wstring& p) {
    if (p.compare(0, 4, L"\\\\?\\") == 0) return p;
    if (p.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + p.substr(2);
    return L"\\\\?\\" + p;
}

std::wstring ShownPath(const std::wstring& p) {
    if (p.compare(0, 8, L"\\\\?\\UNC\\") == 0) return L"\\\\" + p.substr(8);
    if (p.compare(0, 4, L"\\\\?\\") == 0) return p.substr(4);
    return p;
}

std::wstring FinalPath(const std::wstring& p) {
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return p;
    wchar_t buf[4096];
    const DWORD n = GetFinalPathNameByHandleW(h, buf, 4096, FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (n == 0 || n >= 4096) return p;
    return std::wstring(buf, n);
}

std::wstring ExePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

std::wstring TempDir() {
    wchar_t tmp[MAX_PATH + 1] = {};
    const DWORD n = GetTempPathW(MAX_PATH + 1, tmp);
    return n ? std::wstring(tmp, n) : std::wstring(L".\\");
}

namespace {

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    wchar_t* p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out = p;
    CoTaskMemFree(p);
    return out;
}

}  // namespace

std::wstring LocalAppDataDir() { return KnownFolder(FOLDERID_LocalAppData); }
std::wstring UserDataDir() {
    std::wstring local;
    if (GetEnv("LOCALAPPDATA", &local) && !local.empty()) return local;  // (a run can point it elsewhere)
    return LocalAppDataDir();
}
void InitTextLocale() {}
std::wstring KernelPath(const std::wstring& p) { return FullPath(p); }
std::wstring ConfigDir() { return KnownFolder(FOLDERID_LocalAppData); }
std::wstring DocumentsDir() { return KnownFolder(FOLDERID_Documents); }
std::wstring HomeDir() { return KnownFolder(FOLDERID_Profile); }

// ---------------------------------------------------------------- environment

bool GetEnv(const char* name, std::wstring* value) {
    const std::wstring wname = FromUtf8(name);
    const DWORD n = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (n == 0) return false;
    std::wstring v(n, L'\0');
    const DWORD m = GetEnvironmentVariableW(wname.c_str(), v.data(), n);
    if (m >= n) return false;
    v.resize(m);
    if (value) *value = v;
    return true;
}

void SetEnv(const char* name, const std::wstring& value) {
    const std::wstring wname = FromUtf8(name);
    SetEnvironmentVariableW(wname.c_str(), value.empty() ? nullptr : value.c_str());
    _wputenv_s(wname.c_str(), value.c_str());  // the CRT's copy (getenv) too
}

// ---------------------------------------------------------------- files

FILE* OpenFile(const std::filesystem::path& p, const char* mode) {
    FILE* f = nullptr;
    const std::wstring wmode = FromUtf8(mode);
    if (_wfopen_s(&f, p.c_str(), wmode.c_str()) != 0) return nullptr;
    return f;
}

namespace {

int64_t Ticks(const FILETIME& ft) {
    return static_cast<int64_t>((static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
}

}  // namespace

bool Stat(const std::filesystem::path& p, FileInfo* out) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) return false;
    if (out) {
        out->isDir = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        out->readOnly = (a.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
        out->size = (static_cast<uint64_t>(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
        out->writeTime = Ticks(a.ftLastWriteTime);
    }
    return true;
}

bool StatFile(const std::filesystem::path& p, FileInfo* out) {
    // Attribute access only: no data is read, and no sharing rule of another process can refuse it. Without FILE_FLAG_OPEN_REPARSE_POINT
    // a symbolic link or junction on the way is followed to the file it names.
    // The \\?\ form, so a path over 260 characters (a staging folder of a mod manager) opens too.
    const std::filesystem::path longPath = p.empty() ? p : LongFsPath(p);
    HANDLE h = CreateFileW(longPath.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION bi{};
    const bool ok = GetFileInformationByHandle(h, &bi) != 0;
    CloseHandle(h);
    if (!ok) return false;
    if (out) {
        out->isDir = (bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        out->readOnly = (bi.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
        out->size = (static_cast<uint64_t>(bi.nFileSizeHigh) << 32) | bi.nFileSizeLow;
        out->writeTime = Ticks(bi.ftLastWriteTime);
    }
    return true;
}

bool ReadWholeFile(const std::filesystem::path& p, std::vector<uint8_t>* out, uint64_t maxBytes, int64_t* writeTime) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0 && static_cast<uint64_t>(size.QuadPart) <= maxBytes;
    if (ok && writeTime) {
        FILETIME ft{};
        ok = GetFileTime(h, nullptr, nullptr, &ft) != 0;
        *writeTime = Ticks(ft);
    }
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        size_t done = 0;
        while (done < out->size()) {
            DWORD got = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(out->size() - done, size_t{1} << 30));
            if (!ReadFile(h, out->data() + done, chunk, &got, nullptr) || got == 0) {
                ok = false;
                break;
            }
            done += got;
        }
    }
    CloseHandle(h);
    return ok;
}

bool ReadPrefix(const std::filesystem::path& p, uint64_t maxBytes, std::vector<uint8_t>* out, uint64_t* fileSize) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    if (fileSize) *fileSize = static_cast<uint64_t>(size.QuadPart);
    out->resize(static_cast<size_t>(std::min<uint64_t>(maxBytes, static_cast<uint64_t>(size.QuadPart))));
    size_t got = 0;
    while (got < out->size()) {
        DWORD n = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(out->size() - got, size_t{1} << 30));
        if (!ReadFile(h, out->data() + got, want, &n, nullptr) || n == 0) break;
        got += n;
    }
    out->resize(got);
    CloseHandle(h);
    return true;
}

uint64_t PeakMemoryBytes() {
    PROCESS_MEMORY_COUNTERS pmc{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return 0;
    return static_cast<uint64_t>(pmc.PeakWorkingSetSize);
}

bool MoveReplacing(const std::filesystem::path& from, const std::filesystem::path& to) {
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

bool MovePath(const std::filesystem::path& from, const std::filesystem::path& to) {
    return MoveFileW(from.c_str(), to.c_str()) != 0;
}

bool MoveNoCopy(const std::filesystem::path& from, const std::filesystem::path& to) {
    return MoveFileExW(from.c_str(), to.c_str(), 0) != 0;  // (no flags: neither a replace nor a copy across volumes)
}

bool HardLink(const std::filesystem::path& link, const std::filesystem::path& target) {
    return CreateHardLinkW(link.c_str(), target.c_str(), nullptr) != 0;
}

bool RemoveFile(const std::filesystem::path& p, bool* sharingViolation) {
    const bool ok = DeleteFileW(p.c_str()) != 0;
    if (sharingViolation) *sharingViolation = !ok && GetLastError() == ERROR_SHARING_VIOLATION;
    return ok;
}

bool OpenForWriting(const std::filesystem::path& p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return false;
    }
    return GetLastError() == ERROR_SHARING_VIOLATION;
}

bool NotInUse(const std::filesystem::path& p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

bool SetReadOnly(const std::filesystem::path& p, bool readOnly) {
    return SetFileAttributesW(p.c_str(), readOnly ? FILE_ATTRIBUTE_READONLY : FILE_ATTRIBUTE_NORMAL) != 0;
}

bool IdentityOf(const std::filesystem::path& p, FileIdentity* out) {
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION i{};
    const bool ok = GetFileInformationByHandle(h, &i) != 0;
    CloseHandle(h);
    if (ok && out) {
        out->volume = i.dwVolumeSerialNumber;
        out->index = static_cast<uint64_t>(i.nFileIndexHigh) << 32 | i.nFileIndexLow;
        out->isDir = (i.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    return ok;
}

uint32_t LastError() { return GetLastError(); }
bool ErrorIsNotFound(uint32_t err) { return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND; }

bool MoveFileRetrying(const std::filesystem::path& from, const std::filesystem::path& to, bool replace, uint32_t* err, unsigned maxWaitMs) {
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    for (int i = 0;; ++i) {
        if (MoveFileExW(from.c_str(), to.c_str(), flags)) return true;
        const DWORD e = GetLastError();
        const bool transient = e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION || e == ERROR_ACCESS_DENIED;
        if (i >= static_cast<int>(maxWaitMs / 50) || !transient) {
            if (err) *err = e;
            SetLastError(e);
            return false;
        }
        Sleep(50);
    }
}

uint32_t ProbeWritable(const std::filesystem::path& p) {
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int i = 0; i <= 200; ++i) {
        h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION) break;
        Sleep(50);
    }
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    CloseHandle(h);
    return 0;
}

bool FlushFile(const std::filesystem::path& p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = FlushFileBuffers(h) != 0;
    CloseHandle(h);
    return ok;
}

bool CodePageToUtf8(uint32_t codePage, const uint8_t* bytes, size_t n, std::string* out) {
    const char* s = reinterpret_cast<const char*>(bytes);
    const int wn = MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, s, static_cast<int>(n), nullptr, 0);
    if (wn <= 0) return false;
    std::wstring w(static_cast<size_t>(wn), L'\0');
    MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, s, static_cast<int>(n), w.data(), wn);
    const int un = WideCharToMultiByte(CP_UTF8, 0, w.data(), wn, nullptr, 0, nullptr, nullptr);
    out->assign(static_cast<size_t>(std::max(un, 0)), '\0');
    if (un > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), wn, out->data(), un, nullptr, nullptr);
    return true;
}

std::string ErrorText(uint32_t err) {
    wchar_t buf[512];
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, err, 0, buf, static_cast<DWORD>(std::size(buf)), nullptr);
    std::wstring w(buf, n);
    while (!w.empty() && (w.back() == L'\r' || w.back() == L'\n' || w.back() == L' ' || w.back() == L'.')) w.pop_back();
    return ToUtf8(w);
}

bool ErrorIsCrossDevice(uint32_t err) { return err == ERROR_NOT_SAME_DEVICE; }

bool CanReplaceFile(const std::filesystem::path& p) {
    HANDLE h = CreateFileW(p.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

namespace {

// One argument of a command line for CreateProcessW, quoted so that CommandLineToArgvW reads it back.
std::wstring QuoteWinArg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring r = L"\"";
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') {
            ++bs;
        } else if (c == L'"') {
            r.append(bs * 2 + 1, L'\\');
            r += c;
            bs = 0;
        } else {
            r.append(bs, L'\\');
            bs = 0;
            r += c;
        }
    }
    r.append(bs * 2, L'\\');
    return r + L"\"";
}

}  // namespace

bool RunWithTimeout(const std::vector<std::wstring>& args, const std::wstring& outFile, uint32_t timeoutMs, int* code, bool* timedOut,
                    std::string* error) {
    if (timedOut) *timedOut = false;
    if (args.empty()) {
        if (error) *error = "no program to run";
        return false;
    }
    const std::wstring& exe = args[0];
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE h = CreateFileW(outFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "cannot create " + ToUtf8(outFile);
        return false;
    }
    std::wstring cmd;
    for (size_t i = 0; i < args.size(); ++i) cmd += (i ? L" " : L"") + QuoteWinArg(args[i]);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = h;
    si.hStdError = h;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    // A job object of our own, set to kill what is in it when closed: the program and whatever it starts end with this call, and
    // nothing else is touched. Started suspended so it is in the job before it runs.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li)) {
            CloseHandle(job);
            job = nullptr;
        }
    }
    BOOL ok = CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    if (!ok) {
        const DWORD le = GetLastError();
        CloseHandle(h);
        if (job) CloseHandle(job);
        if (error) *error = "cannot start " + ToUtf8(exe) + " (error " + std::to_string(le) + ")";
        return false;
    }
    if (job && !AssignProcessToJobObject(job, pi.hProcess)) {
        CloseHandle(job);
        job = nullptr;
    }
    ResumeThread(pi.hThread);
    auto stop = [&] {
        if (job) TerminateJobObject(job, 1);
        else TerminateProcess(pi.hProcess, 1);  // the process this call started, by its handle
        WaitForSingleObject(pi.hProcess, 10000);
    };
    const DWORD waited = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (waited == WAIT_FAILED) {
        const DWORD le = GetLastError();
        stop();
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        CloseHandle(h);
        if (job) CloseHandle(job);
        if (error) *error = "waiting for " + ToUtf8(exe) + " failed (error " + std::to_string(le) + "); it was stopped";
        return false;
    }
    if (waited == WAIT_TIMEOUT) {
        stop();
        if (timedOut) *timedOut = true;
    }
    DWORD ec = 0;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(h);
    if (job) CloseHandle(job);  // kill-on-close: nothing the program left running outlives this call
    *code = static_cast<int>(ec);
    return true;
}

std::wstring FindOnPath(const std::wstring& name) {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = SearchPathW(nullptr, name.c_str(), L".exe", static_cast<DWORD>(std::size(buf)), buf, nullptr);
    return n > 0 && n < std::size(buf) ? std::wstring(buf, n) : std::wstring();
}

std::filesystem::path LongFsPath(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::path a = std::filesystem::absolute(p, ec);
    if (ec) return p;
    a = a.lexically_normal();
    a.make_preferred();
    const std::wstring w = a.wstring();
    if (w.rfind(L"\\\\?\\", 0) == 0) return a;
    if (w.rfind(L"\\\\", 0) == 0) return std::filesystem::path(L"\\\\?\\UNC\\" + w.substr(2));
    return std::filesystem::path(L"\\\\?\\" + w);
}

std::wstring FromAnsi(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool MakeDir(const std::filesystem::path& p) { return CreateDirectoryW(p.c_str(), nullptr) != 0; }
bool RemoveDir(const std::filesystem::path& p) { return RemoveDirectoryW(p.c_str()) != 0; }

bool SetWriteTime(const std::filesystem::path& p, int64_t writeTime) {
    HANDLE h = CreateFileW(p.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    FILETIME ft;
    ft.dwLowDateTime = static_cast<DWORD>(static_cast<uint64_t>(writeTime));
    ft.dwHighDateTime = static_cast<DWORD>(static_cast<uint64_t>(writeTime) >> 32);
    const bool ok = SetFileTime(h, nullptr, nullptr, &ft) != 0;
    CloseHandle(h);
    return ok;
}

MappedFile::~MappedFile() { Close(); }

bool MappedFile::Open(const std::filesystem::path& p, bool* cannotOpen) {
    Close();
    if (cannotOpen) *cannotOpen = false;
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        if (cannotOpen) *cannotOpen = true;
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f, &size)) {
        CloseHandle(f);
        return false;
    }
    size_ = static_cast<size_t>(size.QuadPart);
    if (size_ == 0) {
        CloseHandle(f);
        return true;
    }
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(f);  // the mapping keeps the file open
    if (!m) {
        size_ = 0;
        return false;
    }
    data_ = static_cast<const uint8_t*>(MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0));
    if (!data_) {
        CloseHandle(m);
        size_ = 0;
        return false;
    }
    handle_ = m;
    return true;
}

void MappedFile::Close() {
    if (data_) UnmapViewOfFile(data_);
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
    data_ = nullptr;
    handle_ = nullptr;
    size_ = 0;
}

InputFile::~InputFile() { Close(); }

bool InputFile::Open(const std::filesystem::path& p, std::string* why) {
    Close();
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (why) *why = "error " + std::to_string(GetLastError());
        return false;
    }
    h_ = reinterpret_cast<intptr_t>(h);
    return true;
}

bool InputFile::Read(uint8_t* dst, size_t n, size_t* got) {
    *got = 0;
    DWORD g = 0;
    if (!ReadFile(reinterpret_cast<HANDLE>(h_), dst, static_cast<DWORD>(std::min<size_t>(n, 1u << 30)), &g, nullptr)) return false;
    *got = g;
    return true;
}

void InputFile::Close() {
    if (h_ != -1) CloseHandle(reinterpret_cast<HANDLE>(h_));
    h_ = -1;
}

bool ListDir(const std::filesystem::path& dir, std::vector<DirEntry>* out, uint32_t* volume) {
    out->clear();
    HANDLE h = CreateFileW(dir.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    if (volume) {
        BY_HANDLE_FILE_INFORMATION fi{};
        if (GetFileInformationByHandle(h, &fi)) *volume = fi.dwVolumeSerialNumber;
    }
    std::vector<uint64_t> buf(64 * 1024 / 8);
    FILE_INFO_BY_HANDLE_CLASS cls = FileIdBothDirectoryRestartInfo;
    while (GetFileInformationByHandleEx(h, cls, buf.data(), static_cast<DWORD>(buf.size() * 8))) {
        cls = FileIdBothDirectoryInfo;
        auto* p = reinterpret_cast<const uint8_t*>(buf.data());
        for (;;) {
            auto* e = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(p);
            std::wstring name(e->FileName, e->FileNameLength / sizeof(wchar_t));
            if (name != L"." && name != L"..") {
                DirEntry d;
                d.name = std::move(name);
                d.isDir = (e->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                d.isLink = (e->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
                d.size = static_cast<uint64_t>(e->EndOfFile.QuadPart);
                d.writeTime = e->LastWriteTime.QuadPart;
                d.fileId = static_cast<uint64_t>(e->FileId.QuadPart);
                out->push_back(std::move(d));
            }
            if (!e->NextEntryOffset) break;
            p += e->NextEntryOffset;
        }
    }
    CloseHandle(h);
    return true;
}

bool ListMatching(const std::filesystem::path& pattern, std::vector<DirEntry>* out) {
    out->clear();
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (f == INVALID_HANDLE_VALUE) return false;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        DirEntry d;
        d.name = name;
        d.isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        d.isLink = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        d.size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        d.writeTime = Ticks(fd.ftLastWriteTime);
        out->push_back(std::move(d));
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return true;
}

bool VolumeSize(const std::filesystem::path& p, uint64_t* total, uint64_t* freeBytes) {
    ULARGE_INTEGER t{}, f{};
    if (!GetDiskFreeSpaceExW(p.c_str(), &f, &t, nullptr)) return false;
    if (total) *total = t.QuadPart;
    if (freeBytes) *freeBytes = f.QuadPart;
    return true;
}

// ---------------------------------------------------------------- the Recycle Bin

namespace {

bool ReadDword(HKEY root, const std::wstring& key, const wchar_t* name, DWORD* v) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD type = 0, size = sizeof(DWORD), val = 0;
    const bool ok = RegQueryValueExW(h, name, nullptr, &type, reinterpret_cast<BYTE*>(&val), &size) == ERROR_SUCCESS && type == REG_DWORD;
    RegCloseKey(h);
    if (ok) *v = val;
    return ok;
}

// Windows' default bin size when the volume has no MaxCapacity value: 10% of the first 40 GB plus 5% of the rest.
uint64_t DefaultCapacity(uint64_t volumeBytes) {
    const uint64_t first = 40ull * 1000 * 1000 * 1000;
    if (volumeBytes <= first) return volumeBytes / 10;
    return first / 10 + (volumeBytes - first) / 20;
}

}  // namespace

size_t RecycleMaxPath() { return MAX_PATH - 12; }

bool RecycleFile(const std::filesystem::path& full, uint64_t size, std::string* why, uint64_t* overLimit) {
    *overLimit = 0;
    {
        const wchar_t* pol = L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer";
        DWORD u = 0, m = 0;
        const bool uSet = ReadDword(HKEY_CURRENT_USER, pol, L"NoRecycleFiles", &u) && u != 0;
        const bool mSet = ReadDword(HKEY_LOCAL_MACHINE, pol, L"NoRecycleFiles", &m) && m != 0;
        if (uSet || mSet) {
            *why = "the NoRecycleFiles policy is set: Windows deletes files at once instead of using the Recycle Bin";
            return false;
        }
    }
    wchar_t root[MAX_PATH] = {};
    if (!GetVolumePathNameW(full.c_str(), root, MAX_PATH)) {
        *why = "cannot find the volume of " + ToUtf8(full.wstring());
        return false;
    }
    if (GetDriveTypeW(root) != DRIVE_FIXED) {
        *why = "its drive has no Recycle Bin";
        return false;
    }
    // The bin's limit on this volume (Explorer's Recycle Bin properties; Windows' default when the volume has none).
    wchar_t guid[MAX_PATH] = {};
    std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket";
    DWORD nuke = 0, maxMb = 0;
    bool haveMax = false;
    if (GetVolumeNameForVolumeMountPointW(root, guid, MAX_PATH)) {
        const std::wstring g = guid;
        const size_t a = g.find(L'{'), b = g.find(L'}');
        if (a != std::wstring::npos && b != std::wstring::npos) {
            const std::wstring vkey = key + L"\\Volume\\" + g.substr(a, b - a + 1);
            ReadDword(HKEY_CURRENT_USER, vkey, L"NukeOnDelete", &nuke);
            haveMax = ReadDword(HKEY_CURRENT_USER, vkey, L"MaxCapacity", &maxMb);
        }
    }
    DWORD globalNuke = 0;
    if (ReadDword(HKEY_CURRENT_USER, key, L"NukeOnDelete", &globalNuke) && globalNuke) nuke = 1;
    if (nuke) {
        *why = "the Recycle Bin of its drive is set to delete files at once";
        return false;
    }
    ULARGE_INTEGER total = {};
    if (!GetDiskFreeSpaceExW(root, nullptr, &total, nullptr)) {
        *why = "cannot read the size of its drive";
        return false;
    }
    const uint64_t limit = haveMax ? static_cast<uint64_t>(maxMb) * 1024 * 1024 : DefaultCapacity(total.QuadPart);
    if (size > limit) {
        *overLimit = limit;
        return false;
    }
    // The shell's undoable delete; the path ends in two NULs.
    std::wstring from = full.wstring();
    from.push_back(L'\0');
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op = {};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_NOCONFIRMMKDIR;
    const int rc = SHFileOperationW(&op);
    if (rc != 0 || op.fAnyOperationsAborted) {
        char b[64];
        snprintf(b, sizeof(b), "the shell refused (code 0x%X)", rc);
        *why = b;
        return false;
    }
    if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES) {
        *why = "the file is still there after the shell's delete";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- locks

FileLock::~FileLock() { Unlock(); }

bool FileLock::Lock(const std::filesystem::path& p, bool wait) {
    Unlock();
    error_ = 0;
    held_ = false;
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error_ = GetLastError();
        return false;
    }
    OVERLAPPED ov{};
    if (!LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | (wait ? 0 : LOCKFILE_FAIL_IMMEDIATELY), 0, MAXDWORD, MAXDWORD, &ov)) {
        error_ = GetLastError();
        held_ = error_ == ERROR_LOCK_VIOLATION;
        CloseHandle(h);
        return false;
    }
    h_ = reinterpret_cast<intptr_t>(h);
    return true;
}

bool FileLock::LockTemporary(const std::filesystem::path& p, const std::string& text) {
    Unlock();
    error_ = 0;
    held_ = false;
    // No sharing at all and delete-on-close: a second opener fails with a sharing violation, the name goes when the handle closes (also
    // when the process dies), and there is no unlock-then-delete moment.
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error_ = GetLastError();
        held_ = error_ == ERROR_SHARING_VIOLATION || error_ == ERROR_LOCK_VIOLATION;
        return false;
    }
    SetEndOfFile(h);  // (a file left by a dead process: its text goes)
    DWORD n = 0;
    WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
    h_ = reinterpret_cast<intptr_t>(h);
    temporary_ = true;
    return true;
}

void FileLock::Unlock() {
    if (h_ == -1) return;
    HANDLE h = reinterpret_cast<HANDLE>(h_);
    if (!temporary_) {
        OVERLAPPED ov{};
        UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov);
    }
    temporary_ = false;
    CloseHandle(h);  // (a temporary lock's file is deleted here)
    h_ = -1;
}

// ---------------------------------------------------------------- time, threads

uint64_t TickMs() { return GetTickCount64(); }
void SleepMs(unsigned ms) { Sleep(ms); }

int64_t NowFileTime() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return Ticks(ft);
}

bool LocalTime(time_t t, std::tm* out) { return localtime_s(out, &t) == 0; }
bool UtcTime(time_t t, std::tm* out) { return gmtime_s(out, &t) == 0; }
time_t TimeFromUtc(std::tm* t) { return _mkgmtime(t); }

void LowerThreadPriority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }
unsigned ProcessId() { return GetCurrentProcessId(); }

// ---------------------------------------------------------------- processes

namespace {

// One argument quoted for CommandLineToArgvW's rules.
std::wstring Quote(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : a) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        if (c == L'"') out.append(slashes * 2 + 1, L'\\');
        else out.append(slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

std::wstring CommandLine(const std::vector<std::wstring>& args) {
    std::wstring cmd;
    for (const auto& a : args) cmd += (cmd.empty() ? L"" : L" ") + Quote(a);
    return cmd;
}

}  // namespace

Process::~Process() { Forget(); }

void Process::Forget() {
    if (h_) CloseHandle(reinterpret_cast<HANDLE>(h_));
    h_ = 0;
    pid_ = 0;
}

bool Process::Start(const std::vector<std::wstring>& args, const std::wstring& outputFile, bool background, std::string* error) {
    Forget();
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log = nullptr;
    if (!outputFile.empty()) {
        log = CreateFileW(outputFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
        if (log == INVALID_HANDLE_VALUE) {
            if (error) *error = "cannot write " + ToUtf8(outputFile);
            return false;
        }
    }
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = log;
    si.hStdError = log;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = CommandLine(args);
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | (background ? BELOW_NORMAL_PRIORITY_CLASS : 0), nullptr, nullptr, &si, &pi);
    if (log) CloseHandle(log);
    if (!ok) {
        if (error) *error = "cannot start " + ToUtf8(args.empty() ? L"" : args[0]);
        return false;
    }
    CloseHandle(pi.hThread);
    h_ = reinterpret_cast<intptr_t>(pi.hProcess);
    pid_ = pi.dwProcessId;
    return true;
}

bool Process::Attach(unsigned pid, const std::wstring& exeName) {
    Forget();
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    wchar_t name[MAX_PATH * 2] = {};
    DWORD n = static_cast<DWORD>(std::size(name));
    DWORD code = 0;
    bool ok = QueryFullProcessImageNameW(h, 0, name, &n) && GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    if (ok) {
        std::wstring full(name, n);
        const size_t slash = full.find_last_of(L"\\/");
        ok = _wcsicmp(full.substr(slash + 1).c_str(), exeName.c_str()) == 0;
    }
    if (!ok) {
        CloseHandle(h);
        return false;
    }
    h_ = reinterpret_cast<intptr_t>(h);
    pid_ = pid;
    return true;
}

bool Process::Running(int* exitCode) {
    if (!h_) return false;
    HANDLE h = reinterpret_cast<HANDLE>(h_);
    if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) return true;
    DWORD code = 0;
    GetExitCodeProcess(h, &code);
    if (exitCode) *exitCode = static_cast<int>(code);
    return false;
}

int Process::Wait() {
    if (!h_) return -1;
    HANDLE h = reinterpret_cast<HANDLE>(h_);
    WaitForSingleObject(h, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(h, &code);
    return static_cast<int>(code);
}

int RunCommandLine(const std::wstring& commandLine, const std::filesystem::path& outputFile, unsigned timeoutMs) {
    SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
    HANDLE h = CreateFileW(outputFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si = {sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = h;
    si.hStdError = h;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = commandLine;
    int code = -1;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, timeoutMs);
        DWORD c = 9999;
        GetExitCodeProcess(pi.hProcess, &c);
        code = static_cast<int>(c);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return code;
}

int RunCommandLineIO(const std::wstring& commandLine, const std::filesystem::path& stdinFile, const std::filesystem::path& stdoutFile,
                     const std::filesystem::path& stderrFile, unsigned timeoutMs) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE in = CreateFileW(stdinFile.empty() ? L"NUL" : stdinFile.c_str(), GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, 0, nullptr);
    HANDLE out = CreateFileW(stdoutFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
    HANDLE err = stderrFile.empty() ? out : CreateFileW(stderrFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = out;
    si.hStdError = err;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = commandLine;
    int code = -1;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, timeoutMs);
        DWORD c = 9999;
        GetExitCodeProcess(pi.hProcess, &c);
        code = static_cast<int>(c);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (err != out && err != INVALID_HANDLE_VALUE) CloseHandle(err);
    return code;
}

int RunProcess(const std::vector<std::wstring>& args) {
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    std::wstring cmd = CommandLine(args);
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

int RunCaptureArgs(const std::vector<std::wstring>& args, std::string* output) {
    output->clear();
    if (args.empty()) return -1;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = CommandLine(args);
    fflush(stdout);
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(rd);
        CloseHandle(wr);
        return -1;
    }
    CloseHandle(wr);
    char buf[65536];
    DWORD n = 0;
    while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n > 0) output->append(buf, n);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

bool StdinIsPerson() {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(in, &mode)) return true;
    if (GetFileType(in) != FILE_TYPE_PIPE) return false;
    alignas(FILE_NAME_INFO) char buf[sizeof(FILE_NAME_INFO) + 1024 * sizeof(wchar_t)] = {};
    if (!GetFileInformationByHandleEx(in, FileNameInfo, buf, sizeof(buf) - sizeof(wchar_t))) return false;
    const auto* info = reinterpret_cast<const FILE_NAME_INFO*>(buf);
    const std::wstring name(info->FileName, info->FileNameLength / sizeof(wchar_t));
    return name.find(L"msys-") != std::wstring::npos && name.find(L"-pty") != std::wstring::npos;
}

int RunCapture(const std::wstring& commandLine, std::string* output) {
    output->clear();
    FILE* p = _wpopen(commandLine.c_str(), L"rb");
    if (!p) return -1;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), p)) > 0;) output->append(buf, n);
    return _pclose(p);
}

// ---------------------------------------------------------------- console

void SetBinaryStdout() { _setmode(_fileno(stdout), _O_BINARY); }
void SetBinaryStdin() { _setmode(_fileno(stdin), _O_BINARY); }

bool IsTerminal(FILE* f) {
    DWORD mode = 0;
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f)));
    return h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode) != 0;
}

namespace {
void (*g_interrupt)() = nullptr;
BOOL WINAPI InterruptHandler(DWORD) {
    if (g_interrupt) g_interrupt();
    return TRUE;
}
}  // namespace

std::string TerminalId() {
    char b[32];
    snprintf(b, sizeof b, "%p", static_cast<void*>(GetConsoleWindow()));
    return b;
}

void OnInterrupt(void (*fn)()) {
    g_interrupt = fn;
    SetConsoleCtrlHandler(InterruptHandler, TRUE);
}

std::vector<std::wstring> Arguments(int, char**) {
    int n = 0;
    wchar_t** w = CommandLineToArgvW(GetCommandLineW(), &n);
    std::vector<std::wstring> out;
    for (int i = 0; i < n; ++i) out.push_back(w[i]);
    LocalFree(w);
    return out;
}

// ---------------------------------------------------------------- folder watching

struct DirWatcher::Impl {
    HANDLE dir = INVALID_HANDLE_VALUE;
    HANDLE event = nullptr;
    HANDLE wake = nullptr;
    bool recursive = false;
    std::vector<uint8_t> buf;
};

DirWatcher::DirWatcher() : impl_(std::make_unique<Impl>()) {
    impl_->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl_->wake = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

DirWatcher::~DirWatcher() {
    Close();
    CloseHandle(impl_->event);
    CloseHandle(impl_->wake);
}

bool DirWatcher::Open(const std::filesystem::path& dir, bool recursive, size_t bufferBytes) {
    Close();
    impl_->dir = CreateFileW(dir.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    impl_->recursive = recursive;
    impl_->buf.assign(std::max<size_t>(4096, bufferBytes), 0);
    return impl_->dir != INVALID_HANDLE_VALUE;
}

DirWatcher::Result DirWatcher::Wait(std::vector<std::wstring>* names) {
    names->clear();
    Impl& m = *impl_;
    if (WaitForSingleObject(m.wake, 0) == WAIT_OBJECT_0) return Result::Woken;
    if (m.dir == INVALID_HANDLE_VALUE) return Result::Error;
    OVERLAPPED ov{};
    ov.hEvent = m.event;
    ResetEvent(m.event);
    DWORD got = 0;
    const DWORD what = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE |
                       FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;
    if (!ReadDirectoryChangesW(m.dir, m.buf.data(), static_cast<DWORD>(m.buf.size()), m.recursive, what, nullptr, &ov, nullptr))
        return GetLastError() == ERROR_NOTIFY_ENUM_DIR ? Result::Overflow : Result::Error;
    HANDLE wait[2] = {m.event, m.wake};
    if (WaitForMultipleObjects(2, wait, FALSE, INFINITE) != WAIT_OBJECT_0) {
        CancelIoEx(m.dir, &ov);
        GetOverlappedResult(m.dir, &ov, &got, TRUE);
        return Result::Woken;
    }
    if (!GetOverlappedResult(m.dir, &ov, &got, FALSE))
        return GetLastError() == ERROR_NOTIFY_ENUM_DIR ? Result::Overflow : Result::Error;
    if (got == 0) return Result::Overflow;  // the notices didn't fit: anything may have changed
    for (size_t off = 0;;) {
        const auto* fi = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(m.buf.data() + off);
        names->emplace_back(fi->FileName, fi->FileNameLength / sizeof(wchar_t));
        if (!fi->NextEntryOffset) break;
        off += fi->NextEntryOffset;
    }
    return Result::Changes;
}

void DirWatcher::Wake() { SetEvent(impl_->wake); }

void DirWatcher::Close() {
    if (impl_->dir != INVALID_HANDLE_VALUE) CloseHandle(impl_->dir);
    impl_->dir = INVALID_HANDLE_VALUE;
}

// ---------------------------------------------------------------- registry, Steam, the game

std::wstring RegistryString(bool currentUser, const wchar_t* key, const wchar_t* value) {
    wchar_t buf[1024];
    DWORD size = sizeof(buf);
    if (RegGetValueW(currentUser ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_SZ, nullptr, buf, &size) !=
        ERROR_SUCCESS)
        return {};
    return buf;
}

std::wstring GameWindowsFolder(const char* var) {
    if (std::string(var) == "DOCUMENTS") return DocumentsDir();
    std::wstring v;
    return GetEnv(var, &v) ? v : std::wstring();
}

std::vector<std::wstring> SteamLibraries() { return {}; }

std::wstring GameFolder() {
    return RegistryString(false, L"SOFTWARE\\WOW6432Node\\Bethesda Softworks\\Skyrim Special Edition", L"installed path");
}

// ---------------------------------------------------------------- mapped-file faults

bool RunGuardingMappedReads(void (*fn)(void*), void* ctx) {
#ifdef _MSC_VER
    __try {
        fn(ctx);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
#else
    fn(ctx);
    return true;
#endif
}

// ---------------------------------------------------------------- hashing

namespace {

BCRYPT_ALG_HANDLE Sha256Alg() {
    static BCRYPT_ALG_HANDLE alg = [] {
        BCRYPT_ALG_HANDLE a = nullptr;
        if (BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) a = nullptr;
        return a;
    }();
    return alg;
}

}  // namespace

struct Sha256::Impl {
    BCRYPT_HASH_HANDLE h = nullptr;
};

Sha256::Sha256() : impl_(std::make_unique<Impl>()) {
    if (Sha256Alg()) BCryptCreateHash(Sha256Alg(), &impl_->h, nullptr, 0, nullptr, 0, 0);
}

Sha256::~Sha256() {
    if (impl_->h) BCryptDestroyHash(impl_->h);
}

void Sha256::Add(const uint8_t* p, size_t n) {
    while (impl_->h && n) {
        ULONG k = static_cast<ULONG>(std::min<size_t>(n, 1u << 30));
        BCryptHashData(impl_->h, const_cast<PUCHAR>(p), k, 0);
        p += k;
        n -= k;
    }
}

std::string Sha256::Finish() {
    std::string out(32, '\0');
    if (!impl_->h || BCryptFinishHash(impl_->h, reinterpret_cast<PUCHAR>(out.data()), 32, 0) != 0) return {};
    return out;
}

}  // namespace skqe::platform
#endif  // _WIN32
